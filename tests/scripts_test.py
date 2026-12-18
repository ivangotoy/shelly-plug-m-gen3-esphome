#!/usr/bin/env python3
"""Upload and verify scripts against a fake plug: upload.sh preflight and transfer result, verify.sh
identity, image, metrics, layout, promotion and the one guarded recovery upload, and the unit file reader. Every
outside program is a stub on PATH (ssh, curl, docker, sleep); nothing leaves the machine. Fake keys only."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

R = Path(__file__).resolve().parent.parent
bad = []
count = 0


def expect(name, ok):
    global count
    count += 1
    print("PASS" if ok else "FAIL", name)
    if not ok:
        bad.append(name)


def put(path, text):
    path.write_text(text)
    path.chmod(0o700)


PASSWORD = 'pass word "q" #1 \\x'
CURL = r'''#!/usr/bin/env python3
import json, os, sys
a = sys.argv[1:]
url = a[-1]
out = a[a.index("-o") + 1] if "-o" in a else None
fmt = a[a.index("-w") + 1] if "-w" in a else None
auth = None
if "-K" in a:
    line = open(a[a.index("-K") + 1]).read().strip()
    assert line.startswith('user = "') and line.endswith('"'), line
    v, i, s = line[8:-1], 0, ""
    while i < len(v):
        if v[i] == "\\":
            i += 1
        s += v[i]
        i += 1
    auth = s
E = os.environ
code, body = 404, ""
if auth is not None and auth != "web:" + E["WANT_PW"]:
    code = 401
elif url.endswith("/text_sensor/Unit%20ID"):
    code, body = 200, json.dumps({"state": E.get("UNITV", "u")})
elif url.endswith("/switch/Relay"):
    if E.get("RELAY") == "timeout":
        sys.exit(28)
    code, body = 200, json.dumps({"value": E.get("RELAY", "0") == "1"})
elif url.endswith("/state.json"):
    if E.get("STATE") in ("empty", "404"):
        sys.stdout.write("000" if E["STATE"] == "empty" else "404")
        sys.exit(52 if E["STATE"] == "empty" else 0)
    if E.get("STATE") == "timeout" and ":18080/" in url:
        sys.exit(28)
    n = int(open(E["CNT"]).read() or 0) + 1
    open(E["CNT"], "w").write(str(n))
    code, body = 200, json.dumps({"unit": E.get("UNITV", "u"), "boot": "abcd", "rev": 1,
                                  "uptime_s": 100 if E.get("FROZEN") else 100 + n,
                                  "elf": E["ELF"], "upd_state": int(E.get("UPD", "2")),
                                  "relay": E.get("STATE_RELAY", E.get("RELAY", "0")) == "1",
                                  "commissioned": True, "mac": E.get("MACV", "aa:bb:cc:dd:ee:ff"),
                                  "slot": "app0" if ":18080/" in url else "app1"})
elif url.endswith("/metrics"):
    if auth is None:
        code = 401
    else:
        code = 200
        body = ('#TYPE esphome_sensor_value gauge\n'
                'esphome_sensor_value{id="uptime",name="Uptime"} 100\n'
                'esphome_binary_sensor_value{id="trip",name="Trip latched"} 0\n'
                'esphome_switch_value{id="relay",name="Relay"} 0\n')
        if E.get("MODE") != "badmetrics":
            body += "esphome_scrape_complete 1\n"
elif url.endswith("/text_sensor/Partition%20layout"):
    code, body = 200, json.dumps({"state": E["LAYOUT"]})
# REC: the plug after the recovery upload (verify port 18081): the kept image runs ("good"), an image whose ELF
# shares only the prefix ("prefix"), the slot the recovery preflight saw ("same"), or an older image
# ("old": layout without types, no /state.json, curl 52).
if E.get("REC") and " upload " in open(E["TRACE"]).read() and ":18081/" in url:
    mode = E["REC"]
    if url.endswith("/state.json"):
        j = json.loads(body)
        j.update(elf=("ab" * 31 + ("ac" if mode == "prefix" else "ab")),
                 upd_state=2, slot="app0" if mode == "same" else "app1")
        body = json.dumps(j)
    if url.endswith("Firmware%20build"):
        code, body = 200, json.dumps({"state": "elf " + "ab" * 7 + "a"})
    if url.endswith("Update%20check%20state"):
        code, body = 200, json.dumps({"value": 2})
    if mode == "old" and url.endswith("Partition%20layout"):
        body = json.dumps({"state": " ".join(x.split(":")[0] for x in E["LAYOUT"].split())})
    if mode == "old" and url.endswith("/state.json"):
        sys.stdout.write("000")
        sys.exit(52)
if out:
    open(out, "w").write(body)
elif body:
    sys.stdout.write(body)
if E.get("STATE") == "partial" and url.endswith("/state.json"):
    sys.stdout.write("200")
    sys.exit(28)
if fmt:
    sys.stdout.write(str(code))
sys.exit(0 if code < 400 or fmt else 22)
'''
DOCKER = r'''#!/bin/sh
printf '%s\n' "$*" >> "$TRACE"
case " $* " in
  *" upload "*)
    echo "INFO Uploading"
    [ "${XFER:-ok}" = none ] && exit 1
    echo "INFO Handshake complete"
    [ "${XFER:-ok}" = lost ] && exit 1
    echo "INFO OTA successful"
    ;;
esac
'''


def image(elf_byte, hold=False):
    b = bytearray(4096)
    b[0] = 0xE9
    b[32:36] = (0xABCD5432).to_bytes(4, "little")
    b[176:208] = bytes([elf_byte]) * 32
    if hold:  # an image with the relay pin hold carries this text of plug_logic.h
        m = b"inputs not ready within 30 s after the upload restart"
        b[1024:1024 + len(m)] = m
    return bytes(b)


def layout_text():
    t = []
    for line in (R / "work/PlugMG3-stock-2.2.0.csv").read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        a = [x.strip() for x in line.split(",")]
        ty = {"app": 0, "data": 1}[a[1]]
        st = {"ota": 0, "nvs": 2, "ota_0": 0x10, "ota_1": 0x11, "spiffs": 0x82}.get(a[2])
        st = int(a[2], 0) if st is None else st
        t.append(f"{a[0]}@{int(a[3], 16):x}+{int(a[4], 16):x}:{ty:x}/{st:x}/0")
    return " ".join(t)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for folder in ("scripts", "work"):
        shutil.copytree(R / folder, root / folder, ignore=shutil.ignore_patterns(
            ".esphome", "units", "secrets.yaml", "__pycache__"))
    shim = root / "bin"
    shim.mkdir()
    put(shim / "curl", CURL)
    put(shim / "docker", DOCKER)
    put(shim / "ssh", "#!/bin/sh\nexit 0\n")
    put(shim / "sleep", "#!/bin/sh\nexit 0\n")
    put(shim / "seq", "#!/bin/sh\necho 1; echo 2; echo 3\n")
    (root / "work/units").mkdir()
    key = "B" * 43 + "="
    unit = {"name": "u", "api_key": key, "web_username": "web", "web_password": PASSWORD, "ssh_username": "admin",
            "ssh_password": "", "ssh_authorized_keys": "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIBBBB fake\n",
            "ssh_host_key": "", "ap_password": "AAAAAAAAAAAA", "gotify_token": "AAAAAAAAAAAAAAA"}
    import yaml
    (root / "work/units/u.yaml").write_text(yaml.safe_dump(unit))
    out = root / "out"
    out.mkdir()
    (out / "firmware.ota.bin").write_bytes(image(0xCD, True))
    info = subprocess.run([sys.executable, "-I", str(root / "scripts/plugcheck.py"), "image",
                           str(out / "firmware.ota.bin")], capture_output=True, text=True).stdout.strip()
    (out / "image.txt").write_text(info + "\n")
    keep = root / "home/shelly-plug-firmware/u"
    env = dict(PATH=f"{shim}:/usr/bin:/bin", HOME=str(root / "home"), UNIT="u", TRACE=str(root / "trace"),
               WANT_PW=PASSWORD, ELF="cd" * 32, CNT=str(root / "cnt"), LAYOUT=layout_text(),
               LOCK_DIR=str(root / "lock"), TMPDIR=str(root), PLUG_IP="192.0.2.20", PLUG_JUMP="jump")

    def run(script, *args, **kw):
        (root / "trace").write_text("")
        (root / "cnt").write_text("0")
        gh = root / "gh_output"
        gh.write_text("")
        r = subprocess.run(["bash", f"scripts/{script}", *args], cwd=root, env={**env, "GITHUB_OUTPUT": str(gh), **kw},
                           capture_output=True, text=True, timeout=60)
        ups = [x for x in (root / "trace").read_text().splitlines() if " upload " in f" {x} "]
        return r, ups, gh.read_text()

    # unit file reader
    q = subprocess.run([sys.executable, "-I", str(root / "scripts/unitfile.py"), "curl", str(root / "work/units/u.yaml")],
                       capture_output=True, text=True)
    expect("unit_curl_quoting", q.returncode == 0 and q.stdout.strip() == 'user = "web:pass word \\"q\\" #1 \\\\x"')
    for k, v in (("api_key", "A" * 43 + "="), ("web_password", True), ("name", "U!"), ("ssh_authorized_keys", "x")):
        f = root / "bad.yaml"
        f.write_text(yaml.safe_dump(dict(unit, **{k: v})))
        r = subprocess.run([sys.executable, "-I", str(root / "scripts/unitfile.py"), "check", str(f)],
                           capture_output=True, text=True)
        expect(f"unit_check_rejects_{k}", r.returncode == 1)
    f.write_text((root / "work/units/u.yaml").read_text() + "name: v\n")
    r = subprocess.run([sys.executable, "-I", str(root / "scripts/unitfile.py"), "check", str(f)], capture_output=True, text=True)
    expect("unit_check_rejects_duplicate_key", r.returncode == 1)

    # upload.sh
    r, ups, gh = run("upload.sh", "--bogus")
    expect("upload_unknown_argument", r.returncode == 2 and not ups)
    r, ups, gh = run("upload.sh", "--recovery")
    expect("upload_recovery_needs_file", r.returncode == 2 and not ups)
    # The relay may be on: the plug holds it on through the upload restart, so with the relay on only an
    # image that releases the hold is sent; an older image only with the relay off. An unknown relay state refuses.
    r, ups, gh = run("upload.sh", RELAY="1")
    expect("upload_takes_relay_on", r.returncode == 0 and len(ups) == 1 and "committed=true" in gh)
    (root / "old.bin").write_bytes(image(0xAA))
    r, ups, gh = run("upload.sh", "--file", "old.bin", RELAY="1")
    expect("upload_refuses_older_image_relay_on", r.returncode != 0 and not ups and "committed=false" in gh)
    r, ups, gh = run("upload.sh", "--file", "old.bin")
    expect("upload_takes_older_image_relay_off", r.returncode == 0 and len(ups) == 1)
    # Every reading counts: the switch says off, /state.json says on (the relay closed in between): on.
    r, ups, gh = run("upload.sh", "--file", "old.bin", STATE_RELAY="1")
    expect("upload_refuses_older_image_state_relay_on", r.returncode != 0 and not ups and "relay is on" in r.stdout)
    r, ups, gh = run("upload.sh", STATE_RELAY="1")
    expect("upload_takes_hold_image_state_relay_on", r.returncode == 0 and len(ups) == 1 and "relay on" in r.stdout)
    r, ups, gh = run("upload.sh", RELAY="timeout")
    expect("upload_refused_on_relay_timeout", r.returncode != 0 and not ups and "relay state is unknown" in r.stdout)
    r, ups, gh = run("upload.sh", STATE="timeout")
    expect("upload_refused_on_state_timeout", r.returncode != 0 and not ups)
    r, ups, gh = run("upload.sh", UNITV="v")
    expect("upload_refused_wrong_unit", r.returncode != 0 and not ups)
    r, ups, gh = run("upload.sh", LAYOUT=layout_text().replace("+", "+1", 1))
    expect("upload_refuses_other_layout", r.returncode != 0 and not ups)
    legacy = " ".join(x.split(":", 1)[0] for x in layout_text().split())
    r, ups, gh = run("upload.sh", LAYOUT=legacy)
    expect("upload_takes_older_layout_text", r.returncode == 0 and len(ups) == 1)
    # The older-image exception (no /state.json: 404, or an empty reply with curl 52) only for its layout text; a typed
    # layout, or a 200 whose transfer failed (curl 28), refuses.
    for mode in ("empty", "404", "partial"):
        r, ups, gh = run("upload.sh", STATE=mode)
        expect("typed_" + mode, r.returncode != 0 and not ups)
    for mode in ("empty", "404"):
        r, ups, gh = run("upload.sh", STATE=mode, LAYOUT=legacy)
        expect("legacy_" + mode, r.returncode == 0 and len(ups) == 1 and "no /state.json" in r.stdout)
    r, ups, gh = run("upload.sh")
    expect("upload_committed", r.returncode == 0 and len(ups) == 1 and "committed=true" in gh and
           "--file /config/out/firmware.ota.bin" in ups[0])
    rc = json.loads((out / "receipt.json").read_text())
    expect("receipt_has_transfer_and_no_secret", rc.get("transfer") == "committed" and key not in json.dumps(rc) and
           PASSWORD not in json.dumps(rc) and rc.get("pre_slot") == "app0")
    # Between the transfer and its verification another run (other out/) is refused by the lease.
    lease = (root / "lock/shelly-plug-ota.lease").read_text().split()
    expect("upload_sets_lease", len(lease) == 2 and (out / "lease.token").read_text() == lease[0])
    tok = (out / "lease.token").read_text()
    (out / "lease.token").write_text("other")
    r, ups, gh = run("upload.sh")
    expect("other_run_refused_during_lease", r.returncode != 0 and not ups and "lease" in r.stdout)
    (out / "lease.token").write_text(tok)
    r, ups, gh = run("upload.sh", XFER="lost")
    expect("upload_lost_ack_is_unknown", r.returncode != 0 and "transfer=started_unknown" in gh and "committed=true" not in gh)
    r, ups, gh = run("upload.sh", XFER="none")
    tl = [x for x in gh.splitlines() if x.startswith("transfer=")]
    expect("upload_no_handshake_not_started", r.returncode != 0 and tl[-1] == "transfer=not_started" and
           "committed=true" not in gh)
    (out / "firmware.ota.bin").write_bytes(image(0xCE))
    r, ups, gh = run("upload.sh")
    expect("upload_refuses_changed_image", r.returncode != 0 and not ups)
    (out / "firmware.ota.bin").write_bytes(image(0xCD, True))

    # verify.sh (the new image reports the relay on: kept on through the upload restart)
    r, ups, gh = run("verify.sh", RELAY="1")
    cur = keep / "current"
    lg = json.loads((cur / "last-good.json").read_text()) if (cur / "last-good.json").exists() else {}
    # Pass 3: promotion is a new generation selected by one rename of the link "current".
    expect("verify_pass_promotes", r.returncode == 0 and not ups and cur.is_symlink() and lg.get("elf") == "cd" * 32 and
           lg.get("slot") == "app1" and (cur / "last-good.bin").read_bytes() == image(0xCD, True) and
           len(list((keep / "gen").iterdir())) == 1 and len(list((keep / "receipts").iterdir())) == 1)
    expect("verify_ends_lease", not (root / "lock/shelly-plug-ota.lease").exists())
    for name, kw in (("wrong_mac", dict(MACV="aa:bb:cc:dd:ee:00")),):
        (root / "work/units/u.yaml").write_text(yaml.safe_dump(dict(unit, mac="aa:bb:cc:dd:ee:ff")))
        r, ups, gh = run("verify.sh", **kw)
        expect(f"verify_{name}_fails_without_rollback", r.returncode != 0 and not ups and "MAC" in r.stdout)
        r, ups, gh = run("upload.sh", **kw)
        expect(f"upload_refuses_{name}", r.returncode != 0 and not ups)
        (root / "work/units/u.yaml").write_text(yaml.safe_dump(unit))
    rcp = json.loads((out / "receipt.json").read_text())
    rcp["pre_slot"] = "app1"
    (out / "receipt.json").write_text(json.dumps(rcp))
    r, ups, gh = run("verify.sh")
    expect("verify_same_slot_fails", r.returncode != 0 and not ups and "slot" in r.stdout)
    rcp["pre_slot"] = "app0"
    (out / "receipt.json").write_text(json.dumps(rcp))
    gen = next((keep / "gen").iterdir())
    (gen / "last-good.bin").write_bytes(image(0xAB))
    gsha = subprocess.run([sys.executable, "-I", str(root / "scripts/plugcheck.py"), "image", str(gen / "last-good.bin")],
                          capture_output=True, text=True).stdout.split()[0]
    (gen / "last-good.json").write_text(json.dumps({"sha256": gsha}))
    r, ups, gh = run("verify.sh", UPD="3")
    expect("verify_recovery_uses_current_generation", r.returncode != 0 and len(ups) == 1 and
           (out / "last-good.bin").read_bytes() == image(0xAB))
    # The recovery is confirmed only by the full ELF of the kept image in a slot other than the one the recovery
    # upload's preflight saw; the weaker legacy check only for a positively identified older-image response.
    for mode, verdict in (("prefix", "unverified"), ("same", "unverified"),
                          ("good", "verified"), ("old", "verified_legacy")):
        r, ups, _ = run("verify.sh", UPD="3", REC=mode)
        result = json.loads((out / "receipt.json").read_text())
        expect("recovery_" + mode, r.returncode != 0 and len(ups) == 1 and result.get("recovery") == verdict)
    cur.unlink()
    shutil.rmtree(keep / "gen")
    for name, kw in (("wrong_unit", dict(UNITV="v")), ("wrong_elf", dict(ELF="ce" * 32)),
                     ("bad_metrics", dict(MODE="badmetrics")), ("running", dict(UPD="1")),
                     ("layout_type", dict(LAYOUT=layout_text().replace(":1/82/0", ":1/81/0", 1))),
                     ("lost_ack_state3", dict(UPD="3", ROLLBACK="0")),
                     ("frozen", dict(FROZEN="1")), ("partial", dict(STATE="partial"))):
        (keep / "last-good.bin").write_bytes(image(0xAA))
        (keep / "last-good.json").write_text(json.dumps({"sha256": "x"}))
        r, ups, gh = run("verify.sh", **kw)
        expect(f"verify_{name}_fails_without_rollback", r.returncode != 0 and not ups and
               (keep / "last-good.bin").read_bytes() == image(0xAA) and not (keep / "gen").exists())
        why = {"wrong_unit": "Unit ID is", "running": "self-check not finished", "bad_metrics": "incomplete scrape"}
        if name in why:
            expect("reached_" + name, why[name] in r.stdout)
    (keep / "last-good.bin").write_bytes(image(0xAA))
    sha = subprocess.run([sys.executable, "-I", str(root / "scripts/plugcheck.py"), "image", str(keep / "last-good.bin")],
                         capture_output=True, text=True).stdout.split()[0]
    (keep / "last-good.json").write_text(json.dumps({"sha256": sha}))
    r, ups, gh = run("verify.sh", UPD="3")
    expect("verify_self_check_failed_one_recovery", r.returncode != 0 and len(ups) == 1 and
           "--file /config/out/last-good.bin" in ups[0] and (keep / "last-good.bin").read_bytes() == image(0xAA))
    (keep / "last-good.json").write_text(json.dumps({"sha256": "0" * 64}))
    r, ups, gh = run("verify.sh", UPD="3")
    expect("verify_recovery_refused_on_record_mismatch", r.returncode != 0 and not ups)
    shutil.rmtree(keep)
    r, ups, gh = run("verify.sh", UPD="3")
    expect("verify_no_kept_image_no_upload", r.returncode != 0 and not ups)
    # The image is read under the lock: a run that waited for it (the flock stub lets the holder put another valid
    # image in out/ just before the lock is taken) finds the change before any transfer or promotion.
    put(shim / "flock", '#!/bin/sh\ncp "$SWAP" out/firmware.ota.bin\n')
    (root / "other").write_bytes(image(0xEF, True))
    for cmd in ("upload.sh", "verify.sh"):
        (out / "firmware.ota.bin").write_bytes(image(0xCD, True))
        r, ups, _ = run(cmd, SWAP=str(root / "other"))
        expect("locked_" + cmd, r.returncode != 0 and not ups and "changed since" in r.stdout and
               not (keep / "current").exists())
    (shim / "flock").unlink()
    (out / "firmware.ota.bin").write_bytes(image(0xCD, True))
    (out / "image.txt").unlink()
    r, ups, _ = run("upload.sh")
    expect("missing_manifest", r.returncode != 0 and not ups and "image.txt" in r.stdout)
    (out / "image.txt").write_text(info + "\n")
    # a second run waits for the lock instead of mixing ports, cache and out/
    lockd = root / "lock"
    lockd.mkdir(exist_ok=True)
    holder = subprocess.Popen(["flock", str(lockd / "shelly-plug-ota.lock"), "sleep", "30"])
    try:
        import time
        time.sleep(0.5)
        r, ups, gh = run("upload.sh", LOCK_WAIT="1")
        expect("upload_waits_for_the_lock", r.returncode != 0 and not ups and "holds" in r.stdout)
    finally:
        holder.kill()
        holder.wait()

print(f"passed {count - len(bad)} failed {len(bad)}")
sys.exit(1 if bad else 0)
