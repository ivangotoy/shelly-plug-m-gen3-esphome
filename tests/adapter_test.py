#!/usr/bin/env python3
"""The Digest adapter forwards only the exact routes, ON only, checks the unit's identity before a nonce or a
confirm, refuses a body and never follows a redirect. No network: ask() is replaced, except in the local challenge
fixture (127.0.0.1), which checks that the Digest uri is the exact request target the plug receives."""
import hashlib
import io
import os
import runpy
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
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
# A query field without "=" does not parse strictly: refused like any other unknown request, not an exception.
for m, p in [("GET", "/u/plugmg3/nonce?action=on&rev"), ("POST", "/u/plugmg3/confirm?action=on&nonce")]:
    try:
        got = route(m, p)
    except ValueError as e:
        got = e
    expect(f"malformed query refused {m} {p}", got is None)
# A target with an unclosed IPv6 host bracket does not split: refused, not an exception.
for m, p in [("GET", "//[::1/u/plugmg3/state.json"), ("GET", "http://[::1/u/plugmg3/state.json")]:
    try:
        got = route(m, p)
    except ValueError as e:
        got = e
    expect(f"unclosed IPv6 host refused {m} {p}", got is None)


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
try:
    c, seen = call("GET", "/u/plugmg3/nonce?action=on&rev")
except ValueError:
    c, seen = None, None
expect("malformed query answered 404 without the plug", c == 404 and seen == [])
try:
    c, seen = call("GET", "http://[::1/u/plugmg3/state.json")
except ValueError:
    c, seen = None, None
expect("unclosed IPv6 host answered 404 without the plug", c == 404 and seen == [])
c, seen = call("GET", "/u/plugmg3/state.json", status=302)
expect("state without identity read", seen == [("plugmg3", "GET", "/state.json")])
c, seen = call("POST", f"/u/plugmg3/confirm?action=on&nonce={N}", status=302)
expect("redirect answer refused", c == 502)
nr = a["_NoRedirect"]()
expect("redirects never followed", nr.redirect_request(None, None, 302, "", {}, "http://x/") is None)
# Local challenge fixture: the plug's IDF Digest check compares the request target, query included, with the Digest
# uri, so the adapter must sign the plug path and query it sends (after /u/<unit> is taken off), byte for byte.
# Each request without a login gets a 401 challenge; each authorized one records its target and Authorization header
# and is answered 200 only when realm, nonce, opaque and user are the ones sent and the response verifies against the
# target received (403 otherwise).
REALM, NONCE, USER, PW = "Login Required", "5f2b0c9a7e114d3c", "web", "AAAAAAAA"
logins = []


def _md5(s):
    return hashlib.md5(s.encode()).hexdigest()


def digest_fields(header):
    out = {}
    for part in header[len("Digest "):].split(","):
        k, _, v = part.strip().partition("=")
        out[k] = v[1:-1] if v.startswith('"') else v
    return out


class Plug(BaseHTTPRequestHandler):
    def _answer(self):
        auth = self.headers.get("Authorization")
        if not auth:
            self.send_response(401)
            self.send_header("WWW-Authenticate", f'Digest realm="{REALM}", qop="auth", nonce="{NONCE}", '
                                                 'opaque="0f"')  # the challenge of web_server_idf.cpp (ESPHome 2026.12.1): no algorithm, MD5
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        d = digest_fields(auth)
        logins.append((self.command, self.path, d))
        ha2 = _md5(f"{self.command}:{self.path}")
        want = _md5(f"{_md5(f'{USER}:{REALM}:{PW}')}:{d.get('nonce')}:{d.get('nc')}:{d.get('cnonce')}:{d.get('qop')}:{ha2}")
        echo = (d.get("realm"), d.get("nonce"), d.get("opaque"), d.get("username")) == (REALM, NONCE, "0f", USER)
        ok = echo and d.get("uri") == self.path and d.get("response") == want
        body = b'{"unit":"plugmg3","rev":12}' if self.path == "/state.json" else b'{"ok":true}'
        self.send_response(200 if ok else 403)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body) if ok else 0))
        self.end_headers()
        if ok:
            self.wfile.write(body)

    do_GET = do_POST = _answer

    def log_message(self, *args):
        pass


plug = ThreadingHTTPServer(("127.0.0.1", 0), Plug)
threading.Thread(target=plug.serve_forever, daemon=True).start()
local = {"plugmg3": (f"http://127.0.0.1:{plug.server_address[1]}", USER, PW)}
for m, p, target in [("GET", "/u/plugmg3/state.json", "/state.json"),
                     ("GET", "/u/plugmg3/nonce?action=on&rev=12", "/nonce?action=on&rev=12"),
                     ("POST", f"/u/plugmg3/confirm?action=on&nonce={N}", f"/confirm?action=on&nonce={N}")]:
    logins.clear()
    h = object.__new__(H)
    h.command, h.path, h.headers = m, p, {}
    got = []
    h.send_response = lambda c, *x: got.append(c)
    h.send_header = h.end_headers = lambda *x: None
    h.wfile = io.BytesIO()
    with patch.dict(H.relay.__globals__, UNITS=local):
        h.relay()
    last = logins[-1] if logins else ("", "", {})
    expect(f"digest uri is the exact upstream target {m} {target}",
           got == [200] and last[:2] == (m, target) and last[2].get("uri") == target
           and all(x[2].get("uri") == x[1] for x in logins))
    expect(f"digest response verifies with the received target {m} {target}",
           last[2].get("response") == _md5(f"{_md5(f'{USER}:{REALM}:{PW}')}:{last[2].get('nonce')}:{last[2].get('nc')}:"
                                           f"{last[2].get('cnonce')}:{last[2].get('qop')}:{_md5(f'{m}:{target}')}"))
plug.shutdown()
plug.server_close()
print(f"passed {count - len(bad)} failed {len(bad)}")
sys.exit(1 if bad else 0)
