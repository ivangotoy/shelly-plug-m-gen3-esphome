#!/usr/bin/env python3
"""Exact checks for the scripts: image identity, the plug's JSON answers, the metrics scrape, the partition
layout, and the run receipt. Exit 0 = pass, 1 = fail (reason on stdout), 2 = usage.

  plugcheck.py image FILE                       print "sha256 size elf64" of an OTA app image (checked shape)
  plugcheck.py field FILE KEY                   print one field of an ESPHome entity JSON answer ("value", "state")
  plugcheck.py state FILE UNIT ELF [MAC [SLOT]] check /state.json of the new image (MAC if given; running slot app_0
                                                or app_1, not SLOT if given); print "upd boot uptime slot"
  plugcheck.py pre FILE UNIT [MAC]              preflight on /state.json: unit, MAC, running slot app_0 or app_1;
                                                print the slot and the relay
                                                ("false" only for a clean false, else "true")
  plugcheck.py metrics FILE                     a complete scrape with valid required samples
  plugcheck.py layout CSV TEXT [legacy]         "Partition layout" equals the CSV (label, offset, size, type, subtype,
                                                flags); with "legacy" also the older text (label, offset, size)
  plugcheck.py receipt FILE key=value...        merge values into the run receipt (JSON)
  plugcheck.py holdsafe FILE                    the image releases a relay pin held on through the upload restart
"""

import hashlib
import json
import math
import os
import re
import sys
import time

APP_SLOT = 0x300000
SLOTS = ("app_0", "app_1")  # the app partition labels of work/PlugMG3-stock-2.2.0.csv, as /state.json names them
# Text only images with the relay pin hold have (reason_text of Reason::KEPT_TIMEOUT in work/plug_logic.h; tests/run.sh
# checks it is still there). Such an image releases a held relay pin at boot; an older one never does, so after an
# upload with the relay on it would keep the relay on with every cut-off defeated until the power is removed.
HOLD_MARK = b"inputs not ready within 30 s after the upload restart"
TYPES = {"app": 0x00, "data": 0x01}
SUBTYPES = {
    "app": {"factory": 0x00, "test": 0x20, **{f"ota_{i}": 0x10 + i for i in range(16)}},
    "data": {"ota": 0x00, "phy": 0x01, "nvs": 0x02, "coredump": 0x03, "nvs_keys": 0x04, "efuse": 0x05,
             "undefined": 0x06, "esphttpd": 0x80, "fat": 0x81, "spiffs": 0x82, "littlefs": 0x83},
}
REQUIRED = (("esphome_sensor_value", "Uptime"), ("esphome_binary_sensor_value", "Trip latched"),
            ("esphome_switch_value", "Relay"))
SAMPLE = re.compile(r'^([a-zA-Z_:][a-zA-Z0-9_:]*)(\{(.*)\})? (\S+)$')
LABEL = re.compile(r'([a-zA-Z_][a-zA-Z0-9_]*)="((?:[^"\\]|\\.)*)"(,|$)')


def fail(msg):
    print(msg)
    sys.exit(1)


def image(path):
    b = open(path, "rb").read()
    if len(b) < 256 or b[0] != 0xE9:
        fail(f"{path}: not an ESP app image")
    if len(b) > APP_SLOT:
        fail(f"{path}: {len(b)} bytes do not fit the {APP_SLOT:#x} app slot")
    # esp_app_desc_t follows the image header (24 bytes) and the first segment header (8): magic 0xABCD5432, the
    # app_elf_sha256 at offset 144 in it.
    if int.from_bytes(b[32:36], "little") != 0xABCD5432:
        fail(f"{path}: no app description")
    print(hashlib.sha256(b).hexdigest(), len(b), b[176:208].hex())


def holdsafe(path):
    if HOLD_MARK not in open(path, "rb").read():
        fail(f"{path} is an image without the relay pin hold (an older build): it would keep a held relay on")


def load_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f, parse_constant=lambda c: fail(f"{path}: {c} is not JSON"))
    except (OSError, ValueError) as e:
        fail(f"{path}: not JSON ({type(e).__name__})")


def field(path, key):
    j = load_json(path)
    if not isinstance(j, dict) or key not in j:
        fail(f"{path}: no {key}")
    v = j[key]
    print("true" if v is True else "false" if v is False else v)


def ident(j, unit, mac):
    if not isinstance(j, dict):
        fail("state: not an object")
    if j.get("unit") != unit:
        fail(f"state: unit {j.get('unit')!r}, expected {unit!r}")
    if mac and str(j.get("mac", "")).lower() != mac.lower():
        fail(f"state: MAC {j.get('mac')!r}, expected {mac}")
    if j.get("slot") not in SLOTS:
        fail(f"state: invalid running slot {j.get('slot')!r}")


def pre(path, unit, mac=""):
    j = load_json(path)
    ident(j, unit, mac)
    print(j["slot"], "false" if j.get("relay") is False else "true")


def state(path, unit, elf, mac="", not_slot=""):
    j = load_json(path)
    ident(j, unit, mac)
    if j.get("elf") != elf:
        fail(f"state: the plug runs elf {j.get('elf')!r}, not {elf}")
    if not_slot and j["slot"] == not_slot:
        fail(f"state: still running from {not_slot}, the slot written by the upload is not running")
    for k, t in (("upd_state", int), ("uptime_s", int), ("boot", str), ("relay", bool),
                 ("commissioned", bool)):
        if type(j.get(k)) is not t:
            fail(f"state: {k} missing or not {t.__name__}")
    if not j["commissioned"]:
        fail("state: not commissioned")
    print(j["upd_state"], j["boot"], j["uptime_s"], j["slot"])


def metrics(path):
    try:
        text = open(path, encoding="utf-8").read()
    except (OSError, ValueError):
        fail("metrics: unreadable")
    lines = [x for x in text.split("\n") if x and not x.startswith("#")]
    if not lines or lines[-1] != "esphome_scrape_complete 1":
        fail("metrics: incomplete scrape (no end marker)")
    series = set()
    seen = {}
    for ln in lines:
        m = SAMPLE.match(ln)
        if not m:
            fail("metrics: malformed line")
        labels = {}
        if m.group(3):
            pos = 0
            for lm in LABEL.finditer(m.group(3)):
                if lm.start() != pos:
                    fail("metrics: malformed labels")
                if lm.group(1) in labels:
                    fail("metrics: duplicate label")
                labels[lm.group(1)] = lm.group(2)
                pos = lm.end()
            if pos != len(m.group(3)):
                fail("metrics: malformed labels")
        try:
            v = float(m.group(4))
        except ValueError:
            fail("metrics: value not a number")
        # An empty label value is the label left out (Prometheus data model): not part of the series identity.
        key = (m.group(1), tuple(sorted((k, v) for k, v in labels.items() if v != "")))
        if key in series:
            fail("metrics: duplicate series")
        series.add(key)
        seen[(m.group(1), labels.get("name"))] = v
    for fam, name in REQUIRED:
        v = seen.get((fam, name))
        if v is None or not math.isfinite(v):
            fail(f"metrics: no valid {fam}{{name=\"{name}\"}}")
        if seen.get((fam.replace("_value", "_failed"), name)) == 1:
            fail(f"metrics: {name} marked failed")


def layout(csv, text, legacy=""):
    if legacy not in ("", "legacy"):
        fail("layout: the third argument is only 'legacy'")
    want = set()
    for line in open(csv, encoding="utf-8"):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        a = [x.strip() for x in line.split(",")]
        if len(a) < 5:
            continue
        t = TYPES.get(a[1], None)
        t = int(a[1], 0) if t is None else t
        st = SUBTYPES.get(a[1], {}).get(a[2])
        st = int(a[2], 0) if st is None else st
        flags = (1 if "encrypted" in a[5:] else 0) | (2 if "readonly" in a[5:] else 0)
        want.add(f"{a[0]}@{int(a[3], 16):x}+{int(a[4], 16):x}:{t:x}/{st:x}/{flags:x}")
    got = set(text.split())
    if legacy and got and all(":" not in g for g in got):  # older image: label@offset+size only
        want = {w.split(":", 1)[0] for w in want}
    if not want or got != want or len(text.split()) != len(want):
        fail(f"layout: plug {' '.join(sorted(got))}; file {' '.join(sorted(want))}")
    print(f"{len(want)} entries")


def receipt(path, pairs):
    try:
        with open(path, encoding="utf-8") as f:
            r = json.load(f)
    except (OSError, ValueError):
        r = {}
    # A new upload keeps only what build.sh wrote; a new verification drops the outcomes of an earlier one (recovery=yes
    # is the mark of this upload's recovery transfer and stays).
    if "phase=start" in pairs:
        build = ("revision", "image_sha256", "image_bytes", "elf", "esphome_image")
        r = {k: r[k] for k in build if k in r}
    elif "phase=verify" in pairs:
        for k in ("verify", "boot", "slot", "why"):
            r.pop(k, None)
        if r.get("recovery") != "yes":
            r.pop("recovery", None)
    for p in pairs:
        k, sep, v = p.partition("=")
        if not sep or not re.fullmatch(r"[a-z][a-z0-9_]*", k):
            print(f"receipt: bad item {p!r}", file=sys.stderr)
            sys.exit(2)
        r[k] = v
    r["updated"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(r, f, indent=1, sort_keys=True)
        f.write("\n")
    os.replace(tmp, path)


def main(a):
    n = {"image": (3,), "field": (4,), "state": (5, 6, 7), "pre": (4, 5), "metrics": (3,), "layout": (4, 5),
         "holdsafe": (3,)}
    if len(a) >= 2 and a[1] == "receipt" and len(a) >= 3:
        receipt(a[2], a[3:])
    elif len(a) >= 2 and len(a) in n.get(a[1], ()):
        {"image": image, "field": field, "state": state, "pre": pre, "metrics": metrics, "layout": layout,
         "holdsafe": holdsafe}[a[1]](*a[2:])
    else:
        print(__doc__, file=sys.stderr)
        sys.exit(2)


if __name__ == "__main__":
    main(sys.argv)
