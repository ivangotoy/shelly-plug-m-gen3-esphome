#!/usr/bin/env python3
"""The sntrup761 key exchange of the SSH console: libssh 0.12.2's src/external/sntrup761.c sizes the arrays of its
recursive Decode and Encode by the constant MAX_LEN (761) at every one of 11 levels, about 54 KB of stack for one
encapsulation. work/components/ssh_console/sntrup761.cmake generates a copy sized by len (as OpenSSH's sntrup761.c)
with a link guard at build time and compiles it instead of the shipped file.
Checks: the exact component pin, sntrup761 on and ML-KEM off in work/plugm-full.yaml; the CMake file names the input
and output sha256, the source regex, the generated path and the guard symbol, the component includes it and defers the
swap, ssh_console.cpp declares the guard; under cmake -P the transform turns a synthetic input (the six array sizes,
semicolons, brackets, a backslash, no newline at its end) into the bytes the same edit gives in Python, and the
generator refuses an input that is not the pinned file. The shipped text is not here (no upstream text in the repo):
the comparison of the shipped and the generated file was done once, outside the suite, on the text the output sha256
pins. Prints one PASS or FAIL line per check, then "passed N failed M"."""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CMAKE = ROOT / 'work/components/ssh_console/sntrup761.cmake'
IN_SHA = '09afdc0d2c19356a9b1878027d9d9426b1369220eeeea39aee480ad8cab34696'
OUT_SHA = '5ba1a25544baedadb62543dcf3c8e8bbeca50c56cc19bb36f45f260be943920e'
GUARD = 'plug_sntrup761_len_arrays'
TAIL = ('/* plug: Decode and Encode arrays sized by len as in OpenSSH sntrup761.c */\n'
        'const int plug_sntrup761_len_arrays = 1;\n')
results = []


def check(name, good, detail=''):
    results.append((name, bool(good), detail))


def read(rel):
    p = ROOT / rel
    return p.read_text() if p.is_file() else ''


def cmake_run(work, body):
    """Run body under cmake -P after including the CMake file: (exit status, stderr)."""
    script = Path(work) / 'run.cmake'
    script.write_text('include("%s")\n%s\n' % (CMAKE.as_posix(), body))
    r = subprocess.run(['cmake', '-P', str(script)], capture_output=True, text=True)
    return r.returncode, r.stderr


yaml = read('work/plugm-full.yaml')
check('libssh_pin_exact', re.search(r'^      - david-cermak/libssh==0\.12\.2$', yaml, re.M) and
      'david-cermak/libssh^' not in yaml)
check('libssh_pq_kex_on', re.search(r'^      CONFIG_LIBSSH_SNTRUP761: "y"$', yaml, re.M))
check('libssh_mlkem_off', not re.search(r'CONFIG_LIBSSH_MLKEM\w*:\s*"?y', yaml))

cm = read('work/components/ssh_console/sntrup761.cmake')
init = read('work/components/ssh_console/__init__.py')
cpp = read('work/components/ssh_console/ssh_console.cpp')
check('libssh_cmake_swaps_file',
      IN_SHA in cm and OUT_SHA in cm and GUARD in cm and
      r'"(^|/)libssh-mirror/src/external/sntrup761\\.c$"' in cm and
      '"${dir}/libssh-mirror/src/external/sntrup761.c"' in cm and
      '"${CMAKE_BINARY_DIR}/plug_sntrup761/sntrup761.c"' in cm and
      'joinpath("sntrup761.cmake")' in init and 'include("{SNTRUP761_CMAKE}")' in init and
      'cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL plug_sntrup761_swap)' in init and
      ('extern "C" const int %s;' % GUARD) in cpp and
      cpp.count(GUARD) >= 2)  # declared and used, or the linker never needs the generated file

prefix = cpp.split('void SSHConsole::setup() {', 1)[1].split('this->prompt_', 1)[0]
with tempfile.TemporaryDirectory() as tmp:
    def link_probe(definition):
        code = ('extern "C" const int ' + GUARD + ';\n' + definition +
                'struct Stub { bool ok=true, reached=false; void mark_failed(){ok=false;} void setup(){' +
                prefix + 'reached=true;} }; int main(){ Stub s; s.setup(); return !s.ok + 2*s.reached; }')
        return subprocess.run(['g++', '-O2', '-x', 'c++', '-', '-o', tmp+'/probe'],
                              input=code, text=True, capture_output=True)
    missing = link_probe('')
    wrong = link_probe('const int ' + GUARD + ' = 2;\n')
    wrong_marks = not wrong.returncode and subprocess.run([tmp+'/probe']).returncode == 1  # failed, stopped there
    present = link_probe('const int ' + GUARD + ' = 1;\n')
    check('guard_without_logging', missing.returncode and GUARD in missing.stderr and wrong_marks
          and not present.returncode and subprocess.run([tmp+'/probe']).returncode == 2)  # not failed, went on

# Synthetic input: the four "(MAX_LEN + 1) / 2]" and two "[MAX_LEN / 2]" of the shipped file, lines full of
# semicolons and brackets (CMake list separators), a backslash, other MAX_LEN uses that stay, no newline at the end.
SYNTH = ('#define MAX_LEN 761\n'
         'static void f (uint16_t *out, int len) {\n'
         '  uint16_t ra[(MAX_LEN + 1) / 2];\n  uint16_t ma[(MAX_LEN + 1) / 2];\n'
         '  uint16_t br[MAX_LEN / 2];\n  uint32_t bt[MAX_LEN / 2];\n'
         '  uint16_t re[(MAX_LEN + 1) / 2];\n  uint16_t me[(MAX_LEN + 1) / 2];\n'
         '  x[i]; y[j];; z[[k]]; a[b[c]]; "s;t[u]"; \'\\\\\'; /* \\n */ ${v} @w@\n'
         '  if (len > MAX_LEN) return;\n'
         '}')
expected = (SYNTH.replace('(MAX_LEN + 1) / 2]', '(len + 1) / 2]').replace('[MAX_LEN / 2]', '[len / 2]') +
            TAIL).encode()
with tempfile.TemporaryDirectory() as work:
    src, out = Path(work) / 'in.c', Path(work) / 'out.c'
    src.write_bytes(SYNTH.encode())
    rc, err = cmake_run(work, 'plug_sntrup761_transform("%s" "%s")' % (src.as_posix(), out.as_posix()))
    got = out.read_bytes() if out.is_file() else b''
    check('libssh_generate_exact_bytes', rc == 0 and got == expected and got.count(b'(len + 1) / 2]') == 4 and
          got.count(b'[len / 2]') == 2, 'cmake exit %d: %s' % (rc, err.strip()[:200]))
    out2 = Path(work) / 'out2.c'
    rc, err = cmake_run(work, 'plug_sntrup761_generate("%s" "%s")' % (src.as_posix(), out2.as_posix()))
    check('libssh_generate_refuses_other_input',
          rc != 0 and 'the shipped sntrup761.c is not the pinned libssh 0.12.2 file' in err and not out2.exists(),
          'cmake exit %d: %s' % (rc, err.strip()[:200]))

def swap_trial(order, count):
    from hashlib import sha256
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        src = root / 'lib/libssh-mirror/src/external/sntrup761.c'
        src.parent.mkdir(parents=True)
        src.write_text(SYNTH)
        (root / 'lib/keep.cpp').touch()
        (root / 'lib/CMakeLists.txt').write_text('add_library(fake STATIC keep.cpp' +
            (' libssh-mirror/src/external/sntrup761.c' * count) + ')\n')
        (root / 'console').mkdir()
        (root / 'console/patch.cmake').write_text(cm.replace(IN_SHA, sha256(src.read_bytes()).hexdigest())
                                                   .replace(OUT_SHA, sha256(expected).hexdigest()))
        call = re.search(r'cmake_language\(DEFER [^)]+\)', init)[0]
        (root / 'console/CMakeLists.txt').write_text('include(${CMAKE_CURRENT_SOURCE_DIR}/patch.cmake)\n' + call + '\n')
        (root / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.20)\nproject(probe LANGUAGES CXX)\n'
            'function(idf_component_get_property out component prop)\n'
            '  if(NOT component STREQUAL "david-cermak__libssh")\n    message(FATAL_ERROR "bad component")\n'
            '  elseif(prop STREQUAL "COMPONENT_LIB")\n    set(${out} fake PARENT_SCOPE)\n'
            '  elseif(prop STREQUAL "COMPONENT_DIR")\n    set(${out} "${CMAKE_SOURCE_DIR}/lib" PARENT_SCOPE)\n'
            '  endif()\nendfunction()\n' + ''.join('add_subdirectory(%s)\n' % s for s in order) +
            'file(GENERATE OUTPUT sources.txt CONTENT "$<TARGET_PROPERTY:fake,SOURCES>")\n')
        out = root / 'b'
        r = subprocess.run(['cmake', '-S', root, '-B', out], capture_output=True, text=True)
        if count != 1:
            return r.returncode != 0 and f'{count} shipped sntrup761.c sources' in r.stderr
        gen = out / 'plug_sntrup761/sntrup761.c'
        return (r.returncode == 0 and (out / 'sources.txt').read_text().split(';') == ['keep.cpp', str(gen)]
                and gen.read_bytes() == expected)


for order in [('lib', 'console'), ('console', 'lib')]:
    for count in (0, 1, 2):
        check(f'swap_{order[0]}_first_{count}', swap_trial(order, count))

for name, good, detail in results:
    print(('PASS ' if good else 'FAIL ') + name + ('' if good or not detail else ': ' + detail))
bad = sum(1 for _, g, _ in results if not g)
print('passed %d failed %d' % (len(results) - bad, bad))
sys.exit(1 if bad else 0)
