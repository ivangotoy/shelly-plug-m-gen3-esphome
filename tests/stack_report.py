# Stack frames of the project sources (scripts/build.sh, after the compile): the src component is built with
# -fstack-usage (components/stack_usage), so every translation unit has a .su file next to its object file, one line
# per function: "file:line:col:name", optionally the mangled name, the frame in bytes and the qualifiers (static,
# dynamic, dynamic,bounded). Printed: one line per watched function (the web handlers, get_header_to, web_job_, the
# JSON builders, the Prometheus handler, the SSH console commands), then the 15 largest frames. Only function names,
# bytes and qualifiers: no path, no source text. A function without a line was inlined into its caller.
# The web server task stack is the one the generated web_server_idf.cpp sets (config.stack_size); a frame that runs
# on that task and is larger than the stack minus 1500 B fails the build. A dynamic frame (no compile-time bound) is
# flagged. A frame of the SSH console code (SSHConsole members but the main-loop snapshot_, plugext::ssh_*) larger
# than 1536 B or dynamic fails the build too (dynamic,bounded counts by its bytes).
# Without an argument: the check against synthetic .su lines (one over the threshold must fail), in the host tests,
# and the SSH task stack of work/components/ssh_console/ssh_console.cpp against the peak seen on the plug.
# With the build directory and the generated src directory: the real report (exit 1 on a failure).
from pathlib import Path
import re, sys, tempfile

RESERVE = 1500
# SSH console task: no single frame of its code above SSH_FRAME, none without a compile-time bound. Its stack
# (SSH_TASK_STACK_SIZE) keeps SSH_PEAK plus SSH_HEADROOM: 18356 B used, measured on the plug with the `tasks`
# console command in a sntrup761 session with mid-session rekeys; remeasure there after any libssh or console change.
SSH_FRAME = 1536
SSH = r'(?:^|::)(?:SSHConsole::(?!snapshot_$)\w+|plugext::ssh_\w+)$'
SSH_PEAK, SSH_HEADROOM = 18356, 2048
# Functions that run on the web server task (httpd): the gate applies to them.
HTTPD = [
    r'(?:SettingsHandler|HistoryHandler|UploadRefuse)::\w+',
    r'GuardMiddlewareHandler::(?:handleRequest|handleBody|check_\w+)',
    r'PrometheusHandler::(?!loop$|setup$|dump_config$|get_setup_priority$)\w+',
    r'AsyncWebServerRequest::get_header_to',
    r'plugext::web_job_',
    r'DecisionLog::write_json',
    r'hist_ns::(?:write_json|write_buckets_)',
]
# Watched on other tasks (loop: the web jobs; SSH console task): reported, not gated by the web server stack (the
# SSH console frames have their own budget, SSH_FRAME).
OTHER = [
    r'plugext::(?:state_json_|settings_export_|settings_import_|trip_trace_json_)',
    r'SSHConsole::(?:run_line_|cmd_\w+)',
]
# Must have a frame of their own (virtual, or a console callback whose address is in SSHConsole::COMMANDS_, never
# inlined away): without them the .su files are not the project's, or the SSH console sources were not measured.
REQUIRED = ['SettingsHandler::handleRequest', 'HistoryHandler::handleRequest', 'PrometheusHandler::handleRequest',
            'SSHConsole::cmd_status']


def qualified(name):
    # "virtual void ns::Cls::fn(args) const" -> "ns::Cls::fn"; templates and operator() kept whole.
    depth, cut = 0, len(name)
    for k, ch in enumerate(name):
        if ch in '<':
            depth += 1
        elif ch in '>':
            depth -= 1
        elif ch == '(' and depth == 0 and not name[:k].endswith('operator'):
            cut = k
            break
    head = name[:cut]
    depth, start = 0, 0
    for k, ch in enumerate(head):
        if ch == '<':
            depth += 1
        elif ch == '>':
            depth -= 1
        elif ch == ' ' and depth == 0:
            start = k + 1
    return head[start:] or name


def parse(text):
    out = []
    for line in text.splitlines():
        f = line.rstrip('\n').split('\t')
        if len(f) < 3:
            continue
        m = re.match(r'^.*?:\d+:\d+:(.*)$', f[0])
        name = m.group(1) if m else f[0]
        if not f[-2].strip().isdigit():
            continue
        out.append((qualified(name.strip()), int(f[-2]), f[-1].strip()))
    return out


def stack_size(src):
    p = Path(src) / 'esphome/components/web_server_idf/web_server_idf.cpp'
    if not p.is_file():
        raise SystemExit('FAIL stack report: generated web_server_idf.cpp not found')
    found = re.findall(r'config\.stack_size\s*=\s*(\d+)\s*;', p.read_text())
    if len(found) != 1:
        raise SystemExit('FAIL stack report: web server task stack size not found in web_server_idf.cpp')
    return int(found[0])


def report(frames, stack):
    limit = stack - RESERVE
    seen, rows = set(), []
    for fr in frames:
        if fr not in seen:
            seen.add(fr)
            rows.append(fr)
    if not rows:
        return ['no .su entries: the project sources were not built with -fstack-usage'], False
    lines = [f'web server task stack {stack} B, frame limit {limit} B ({RESERVE} B reserve)']
    ok = True
    for name in REQUIRED:
        if not any(n.endswith(name) for n, _, _ in rows):
            lines.append(f'missing frame: {name}')
            ok = False
    for n, b, q in rows:
        if re.search(SSH, n) and (b > SSH_FRAME or q == 'dynamic'):
            lines.append(f'SSH frame over budget or unbounded: {n} {b} {q} (limit {SSH_FRAME} B)')
            ok = False
    for group, gated in [(HTTPD, True), (OTHER, False)]:
        for pat in group:
            hits = [r for r in rows if re.search(r'(?:^|::)' + pat + r'$', r[0])]
            if not hits:
                lines.append(f'{pat}: inlined (no frame of its own)')
            for n, b, q in sorted(hits, key=lambda r: -r[1]):
                flag = ' DYNAMIC' if q == 'dynamic' else ''
                over = gated and b > limit
                ok = ok and not over
                lines.append(f'{"httpd" if gated else "other"} {n} {b} {q}{flag}{" OVER LIMIT" if over else ""}')
    lines.append('largest frames:')
    for n, b, q in sorted(rows, key=lambda r: -r[1])[:15]:
        lines.append(f'  {n} {b} {q}{" DYNAMIC" if q == "dynamic" else ""}')
    return lines, ok


def ssh_stack_floor_ok(root):
    # The SSH task allocation of the component source (host tests only: the build check sees no work/ directory).
    cpp = (root / 'work/components/ssh_console/ssh_console.cpp').read_text()
    found = re.findall(r'^static const size_t SSH_TASK_STACK_SIZE = (\d+);$', cpp, re.M)
    arg = re.findall(r'xTaskCreate\(\s*&SSHConsole::task_entry_,\s*"ssh_console",\s*([^,]+),', cpp)
    return arg == ['SSH_TASK_STACK_SIZE'] and len(found) == 1 and int(found[0]) - SSH_PEAK >= SSH_HEADROOM


def collect(build):
    text = []
    for p in sorted(Path(build).rglob('*.su')):
        text.append(p.read_text(errors='replace'))
    return parse('\n'.join(text))


def fixture():
    with tempfile.TemporaryDirectory() as t:
        return fixture_in(Path(t))


def fixture_in(d):
    (d / 'src/esphome/components/web_server_idf').mkdir(parents=True)
    (d / 'src/esphome/components/web_server_idf/web_server_idf.cpp').write_text(
        '  httpd_config_t config = HTTPD_DEFAULT_CONFIG();\n  config.stack_size = 4512;\n'
        '  config.stack_size = std::max(config.stack_size, ssl_config.httpd.stack_size);\n')
    (d / 'b/x').mkdir(parents=True)
    base = ('main.cpp:10:8:virtual void plugext::SettingsHandler::handleRequest(esphome::web_server_idf::'
            'AsyncWebServerRequest*)\t_ZN7plugext15SettingsHandler13handleRequestEPN7esphome14web_server_idf21'
            'AsyncWebServerRequestE\t240\tstatic\n'
            'main.cpp:20:8:virtual void plugext::HistoryHandler::handleRequest(esphome::web_server_idf::'
            'AsyncWebServerRequest*)\t96\tstatic\n'
            'prometheus_handler.cpp:49:6:virtual void esphome::prometheus::PrometheusHandler::handleRequest('
            'esphome::web_server_idf::AsyncWebServerRequest*)\t160\tdynamic,bounded\n'
            'ssh_console.cpp:363:6:void esphome::ssh_console::SSHConsole::run_line_(char*)\t32\tstatic\n'
            'ssh_console.cpp:617:5:static int esphome::ssh_console::SSHConsole::cmd_status(void*, int, char**)'
            '\t1072\tstatic\n'
            'main.cpp:25:6:void plugext::settings_export_(std::string&)\t3600\tstatic\n'
            'main.cpp:30:6:std::string plugext::state_json_()\t200\tdynamic\n')
    (d / 'b/x/main.cpp.su').write_text(base)
    frames = collect(d / 'b')
    stack = stack_size(d / 'src')
    lines, ok = report(frames, stack)
    text = '\n'.join(lines)
    results = [
        ('stack_fixture_size', stack == 4512),
        ('stack_fixture_ok', ok and 'OVER LIMIT' not in text),
        ('stack_fixture_names_only', 'main.cpp' not in text and 'AsyncWebServerRequest*' not in text and
         '_ZN7plugext' not in text),
        ('stack_fixture_dynamic_flag', 'state_json_ 200 dynamic DYNAMIC' in text and
         'handleRequest 160 dynamic,bounded\n' in text + '\n'),
        ('stack_fixture_other_task_not_gated', 'other plugext::settings_export_ 3600 static\n' in text + '\n'),
        ('stack_ssh_task_stack_floor', ssh_stack_floor_ok(Path(__file__).resolve().parent.parent)),
    ]
    # SSH console frames: one over 1536 B or one without a compile-time bound fails; 1536 B, a bounded dynamic frame
    # and the status snapshot (built in the main loop) pass.
    ssh = {
        'over_budget': 'main.cpp:1231:13:void plugext::ssh_events(esphome::ssh_console::SSHConsole*)\t1537\tstatic\n',
        'dynamic': 'ssh_console.cpp:617:5:static int esphome::ssh_console::SSHConsole::cmd_status(void*, int, char**)'
                   '\t96\tdynamic\n',
        'at_budget': 'ssh_console.cpp:617:5:static int esphome::ssh_console::SSHConsole::cmd_status(void*, int, char**)'
                     '\t1536\tstatic\n'
                     'main.cpp:1258:13:void plugext::ssh_history(esphome::ssh_console::SSHConsole*)\t1200\t'
                     'dynamic,bounded\n'
                     'ssh_console.cpp:148:6:void esphome::ssh_console::SSHConsole::snapshot_()\t2000\tstatic\n',
    }
    for case, extra in ssh.items():
        (d / 'b/x/main.cpp.su').write_text(base + extra)
        lines, ok = report(collect(d / 'b'), stack)
        text = '\n'.join(lines)
        if case == 'over_budget':
            results.append(('stack_fixture_ssh_frame_over_budget_fails',
                            not ok and 'SSH frame over budget or unbounded: plugext::ssh_events 1537 static' in text))
        elif case == 'dynamic':
            results.append(('stack_fixture_ssh_dynamic_frame_fails',
                            not ok and 'SSH frame over budget or unbounded: esphome::ssh_console::SSHConsole::cmd_status 96 '
                            'dynamic' in text))
        else:
            results.append(('stack_fixture_ssh_frame_at_budget_passes', ok and 'SSH frame over budget or unbounded' not in text))
    over = base + 'main.cpp:40:6:void plugext::web_job_(esphome::web_server_idf::AsyncWebServerRequest*, int, ' \
                  'std::string&&, uint64_t, const char*)\t3013\tstatic\n'
    (d / 'b/x/main.cpp.su').write_text(over)
    lines, ok = report(collect(d / 'b'), stack)
    results.append(('stack_fixture_over_limit_fails', not ok and 'plugext::web_job_ 3013 static OVER LIMIT' in
                    '\n'.join(lines)))
    (d / 'b/x/main.cpp.su').write_text(base.replace('HistoryHandler', 'Other'))
    lines, ok = report(collect(d / 'b'), stack)
    results.append(('stack_fixture_missing_handler_fails', not ok))
    # The SSH console sources without frames (not built with -fstack-usage): the SSH budget would pass unseen.
    (d / 'b/x/main.cpp.su').write_text(''.join(l + '\n' for l in base.splitlines() if 'SSHConsole' not in l))
    lines, ok = report(collect(d / 'b'), stack)
    results.append(('stack_fixture_missing_ssh_frame_fails', not ok and 'missing frame: SSHConsole::cmd_status' in
                    '\n'.join(lines)))
    (d / 'b/x/main.cpp.su').unlink()
    lines, ok = report(collect(d / 'b'), stack)
    results.append(('stack_fixture_no_su_fails', not ok))
    (d / 'src/esphome/components/web_server_idf/web_server_idf.cpp').write_text('config.stack_size = x;\n')
    try:
        stack_size(d / 'src')
        results.append(('stack_fixture_no_stack_size_fails', False))
    except SystemExit:
        results.append(('stack_fixture_no_stack_size_fails', True))
    return results


if len(sys.argv) == 1:
    res = fixture()
    for name, good in res:
        print(('PASS ' if good else 'FAIL ') + name)
    bad = sum(1 for _, g in res if not g)
    print(f'passed {len(res) - bad} failed {bad}')
    sys.exit(1 if bad else 0)
if len(sys.argv) != 3:
    sys.exit('usage: stack_report.py [BUILD_DIR SRC_DIR]')
stack = stack_size(sys.argv[2])
lines, ok = report(collect(sys.argv[1]), stack)
print('\n'.join(lines))
if not ok:
    sys.exit('FAIL stack report: a web server task frame is over the limit, an SSH frame is over its budget or '
             'unbounded, or the project frames are missing')
print('PASS stack report')
