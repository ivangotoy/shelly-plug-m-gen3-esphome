#!/usr/bin/env python3
"""Digest login adapter between nginx on the server and the plugs.

nginx has no Digest client. This small server takes the requests nginx lets through (shelly-plug.vhost) on a Unix
socket and sends each one to the plug of the unit named in the path, with a real Digest exchange (the plug's fresh
challenge is answered for that request). The browser and Prometheus never see a login.

Routes, exact (anything else: 404, nothing is sent to a plug):
  GET  /u/<unit>/state.json                         the plug's snapshot
  GET  /u/<unit>/nonce?action=on&rev=<number>       a confirmation for the revision shown
  POST /u/<unit>/confirm?action=on&nonce=<16 hex>   switch on (no body); only ON: OFF is the plug's own page
  GET  /u/<unit>/metrics                            the scrape (only from the loopback server of the vhost)
Before a nonce or a confirm the adapter reads the plug's /state.json and refuses (409) unless it answers as <unit>.
No redirects are followed; at most 4 requests at a time; 10 s per request; answers are capped.

Units: one line per unit "name url username:password" in the file given by systemd as the credential "units"
(shelly-plug-digest.service) or as UNITS_FILE. For one unit also LOGIN_FILE ("username:password"), PLUG_URL and UNIT
(default plugmg3). SOCKET: default /run/shelly-plug-digest/sock.
"""

import os
import re
import socketserver
import sys
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler
from urllib.parse import parse_qsl, urlsplit

SOCK = os.environ.get("SOCKET", "/run/shelly-plug-digest/sock")
TIMEOUT = 10
CAP = {"state.json": 8192, "nonce": 1024, "confirm": 1024, "metrics": 1 << 20}
SLOTS = threading.BoundedSemaphore(4)
NAME = re.compile(r"[a-z0-9][a-z0-9-]{0,30}")


def _units():
    cred = os.path.join(os.environ.get("CREDENTIALS_DIRECTORY", ""), "units")
    path = os.environ.get("UNITS_FILE") or (cred if os.path.exists(cred) else "")
    units = {}
    if path:
        with open(path, encoding="utf-8") as fh:
            for n, line in enumerate(fh, 1):
                line = line.rstrip("\r\n").lstrip()  # a password may end with a space
                if not line or line.startswith("#"):
                    continue
                parts = line.split(" ", 2)
                user, sep, pw = parts[2].partition(":") if len(parts) == 3 else ("", "", "")
                if len(parts) != 3 or not NAME.fullmatch(parts[0]) or not re.fullmatch(r"http://[0-9.]+", parts[1]) \
                        or not (user and sep and pw):
                    sys.exit(f"{path}:{n}: expected 'name http://ip username:password'")
                units[parts[0]] = (parts[1], user, pw)
        return units
    login = os.environ.get("LOGIN_FILE") or os.path.join(os.environ.get("CREDENTIALS_DIRECTORY", ""), "login")
    with open(login, encoding="utf-8") as fh:
        user, sep, pw = fh.read().rstrip("\r\n").partition(":")
    if not (user and sep and pw):
        sys.exit(f"{login}: expected one line username:password")
    units[os.environ.get("UNIT", "plugmg3")] = (os.environ.get("PLUG_URL", "http://192.0.2.20").rstrip("/"), user, pw)
    return units


UNITS = _units()


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None  # a 3xx answer is returned as an error, never followed


def ask(unit, method, path, cap):
    """One request to the unit's plug; returns (status, content type, body). A new opener per request."""
    base, user, pw = UNITS[unit]
    mgr = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    mgr.add_password(None, base, user, pw)
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoRedirect(),
                                         urllib.request.HTTPDigestAuthHandler(mgr))
    req = urllib.request.Request(base + path, data=b"" if method == "POST" else None, method=method)
    t0 = time.monotonic()
    try:
        r = opener.open(req, timeout=TIMEOUT)
    except urllib.error.HTTPError as e:
        r = e
    with r:
        body = b""
        while len(body) <= cap:
            if time.monotonic() - t0 > 2 * TIMEOUT:
                raise TimeoutError("answer too slow")
            chunk = r.read(65536)
            if not chunk:
                break
            body += chunk
        if len(body) > cap:
            raise ValueError("answer too large")
        return r.status if hasattr(r, "status") else r.code, r.headers.get("Content-Type"), body


def route(method, raw):
    """(unit, kind, plug path) for an allowed request, else None."""
    try:
        u = urlsplit(raw)
        q = parse_qsl(u.query, keep_blank_values=True, strict_parsing=bool(u.query))
    except ValueError:  # a malformed target or query field (no "="): not an allowed request
        return None
    m = re.fullmatch(r"/u/([a-z0-9][a-z0-9-]{0,30})/(state\.json|nonce|confirm|metrics)", u.path)
    if not m or m.group(1) not in UNITS:
        return None
    kind = m.group(2)
    keys = [k for k, _ in q]
    args = dict(q)
    if len(set(keys)) != len(keys):
        return None
    if kind in ("state.json", "metrics"):
        ok = method == "GET" and not q
    elif kind == "nonce":
        ok = method == "GET" and set(keys) == {"action", "rev"} and args["action"] == "on" and \
            re.fullmatch(r"[0-9]{1,9}", args["rev"]) is not None
    else:
        ok = method == "POST" and set(keys) == {"action", "nonce"} and args["action"] == "on" and \
            re.fullmatch(r"[0-9a-fA-F]{16}", args["nonce"]) is not None
    if not ok:
        return None
    path = f"/{kind}" + (f"?{u.query}" if u.query else "")
    return m.group(1), kind, path


def identity_ok(unit):
    status, _, body = ask(unit, "GET", "/state.json", CAP["state.json"])
    return status == 200 and re.search(rb'"unit":"' + unit.encode() + rb'"', body) is not None


class Handler(BaseHTTPRequestHandler):
    def _reply(self, status, ctype, body):
        self.send_response(status)
        self.send_header("Content-Type", ctype or "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def relay(self):
        n = self.headers.get("Content-Length")
        if n not in (None, "", "0") or self.headers.get("Transfer-Encoding"):
            return self._reply(400, "text/plain", b"no body expected\n")
        r = route(self.command, self.path)
        if r is None:
            return self._reply(404, "text/plain", b"not found\n")
        unit, kind, path = r
        if not SLOTS.acquire(blocking=False):
            return self._reply(503, "text/plain", b"busy\n")
        try:
            if kind in ("nonce", "confirm") and not identity_ok(unit):
                return self._reply(409, "application/json", b'{"ok":false,"error":"the plug does not answer as this unit"}')
            status, ctype, body = ask(unit, self.command, path, CAP[kind])
        except Exception as e:  # noqa: BLE001 - the plug does not answer: nginx reports the target as down
            print(f"{self.command} {kind} {unit}: {type(e).__name__}", file=sys.stderr, flush=True)
            status, ctype, body = 502, "text/plain", b"the plug does not answer\n"
        finally:
            SLOTS.release()
        if 300 <= status < 400:
            status, ctype, body = 502, "text/plain", b"redirect refused\n"
        self._reply(status, ctype, body)

    do_GET = relay
    do_POST = relay

    def address_string(self):
        return "nginx"

    def log_message(self, *args):
        pass


class Server(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
    daemon_threads = True


if __name__ == "__main__":
    if os.path.exists(SOCK):
        os.unlink(SOCK)
    with Server(SOCK, Handler) as srv:
        os.chmod(SOCK, 0o660)
        srv.serve_forever()
