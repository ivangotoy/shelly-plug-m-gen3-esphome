#!/usr/bin/env python3
"""The Digest adapter forwards only the exact routes, ON only, checks the unit's identity before a nonce or a
confirm, refuses a body and never follows a redirect. No network: ask() is replaced."""
import io
import os
import runpy
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

R = Path(__file__).resolve().parent.parent
bad = []
count = 0


def expect(name, ok):
    global count
    count += 1
    print("PASS" if ok else "FAIL", name)
    if not ok:
        bad.append(name)


with tempfile.TemporaryDirectory() as tmp:
    units = Path(tmp) / "units"
    units.write_text("plugmg3 http://192.0.2.10 web:AAAAAAAA\nplugmg3-aabbcc http://192.0.2.11 web:BBBBBBBB\n")
    with patch.dict(os.environ, UNITS_FILE=str(units)):
        a = runpy.run_path(str(R / "deploy/nginx/shelly-plug-digest.py"))
        # A password may end with a space (unitfile.py and the plug accept it): only the line end is taken off.
        units.write_text("u http://192.0.2.1 web:abcdefgh \n")
        expect("space", a["_units"]()["u"][2] == "abcdefgh ")
        units.write_text("plugmg3 http://192.0.2.10 web:AAAAAAAA\nplugmg3-aabbcc http://192.0.2.11 web:BBBBBBBB\n")
route, H = a["route"], a["Handler"]
N = "0000000000000001"
cases = [
    ("GET", "/u/plugmg3/state.json", True), ("GET", "/u/plugmg3/state.json?x=1", False),
    ("GET", "/u/plugmg3/nonce?action=on&rev=12", True), ("GET", "/u/plugmg3/nonce?action=off&rev=12", False),
    ("GET", "/u/plugmg3/nonce?action=on&rev=12&rev=13", False), ("GET", "/u/plugmg3/nonce?action=on", False),
    ("POST", f"/u/plugmg3/confirm?action=on&nonce={N}", True), ("POST", f"/u/plugmg3/confirm?action=off&nonce={N}", False),
    ("POST", "/u/plugmg3/confirm?action=on&nonce=1", False), ("GET", f"/u/plugmg3/confirm?action=on&nonce={N}", False),
    ("POST", f"/u/plugmg3/confirm?action=on&nonce={N}&x=", False), ("GET", "/u/other/state.json", False),
    ("GET", "/u/plugmg3/../plugmg3/state.json", False), ("GET", "/switch/Relay", False),
    ("GET", "/u/plugmg3-aabbcc/metrics", True), ("POST", "/u/plugmg3/metrics", False),
]
for m, p, ok in cases:
    expect(f"route {m} {p}", (route(m, p) is not None) == ok)


def call(method, path, plug_unit="plugmg3", headers=None, status=200):
    seen = []

    def ask(unit, meth, pth, cap):
        seen.append((unit, meth, pth))
        if pth == "/state.json":
            return 200, "application/json", b'{"unit":"' + plug_unit.encode() + b'","rev":1}'
        return status, "application/json", b'{"ok":true}'
    h = object.__new__(H)
    h.command, h.path, h.headers = method, path, headers or {}
    got = []
    h.send_response = lambda c, *x: got.append(c)
    h.send_header = h.end_headers = lambda *x: None
    h.wfile = io.BytesIO()
    with patch.dict(H.relay.__globals__, ask=ask):
        h.relay()
    return got[0], seen


c, seen = call("POST", f"/u/plugmg3/confirm?action=on&nonce={N}")
expect("confirm after identity", c == 200 and [s[2] for s in seen] == ["/state.json", f"/confirm?action=on&nonce={N}"])
c, seen = call("POST", f"/u/plugmg3/confirm?action=on&nonce={N}", plug_unit="plugmg3-aabbcc")
expect("confirm refused for another unit", c == 409 and [s[2] for s in seen] == ["/state.json"])
c, seen = call("GET", "/u/plugmg3/nonce?action=on&rev=3", plug_unit="x")
expect("nonce refused for another unit", c == 409 and len(seen) == 1)
c, seen = call("POST", f"/u/plugmg3/confirm?action=on&nonce={N}", headers={"Content-Length": "5"})
expect("body refused", c == 400 and not seen)
c, seen = call("POST", f"/u/plugmg3/confirm?action=off&nonce={N}")
expect("off refused", c == 404 and not seen)
c, seen = call("GET", "/u/plugmg3/state.json", status=302)
expect("state without identity read", seen == [("plugmg3", "GET", "/state.json")])
c, seen = call("POST", f"/u/plugmg3/confirm?action=on&nonce={N}", status=302)
expect("redirect answer refused", c == 502)
nr = a["_NoRedirect"]()
expect("redirects never followed", nr.redirect_request(None, None, 302, "", {}, "http://x/") is None)
print(f"passed {count - len(bad)} failed {len(bad)}")
sys.exit(1 if bad else 0)
