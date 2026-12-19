#!/usr/bin/env python3
"""Strict reader of a unit file (work/units/<unit>.yaml). One reader for provision.py, upload.sh and
verify.sh: a mapping of exact strings, every key once, no unknown key, each value checked as the plug checks it
(plug_logic.h cred_check) plus what the host needs (a 32-byte base64 key that is not all zero, OpenSSH key shapes).

Command line (values go to stdout only, never into argv of another program):
  unitfile.py check FILE                 full check (all keys)
  unitfile.py get FILE KEY               one value, after the check of the keys the scripts use
  unitfile.py curl FILE                  curl config line 'user = "web_username:web_password"' (quoted for curl -K)
"""

import base64
import re
import sys

import yaml

KEYS = ("name", "api_key", "web_username", "web_password", "ssh_username", "ssh_password", "ssh_authorized_keys",
        "ssh_host_key", "ap_password", "gotify_token")
OPTIONAL = ("mac",)
SCRIPT_KEYS = ("name", "api_key", "web_username", "web_password")

# sk- keys: the plug refuses them only as the first key (cred_check reads the first bytes of the whole value); a later
# line goes to libssh 0.12.2 (work/plugm-full.yaml), whose ssh_key_type_from_name knows both sk- types and whose
# server-side check of an sk signature is not under WITH_FIDO2
# (https://gitlab.com/libssh/libssh-mirror/-/raw/libssh-0.12.2/src/pki.c and src/pki_mbedcrypto.c at that tag; FIDO/U2F
# keys are new in 0.12.0: https://www.libssh.org/2026/02/10/libssh-0.12.0-and-0.11.4-security-releases/). An sk login
# end to end on the plug has not been tested.
PUBKEY = re.compile(r"^(ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp(256|384|521)|sk-ssh-ed25519@openssh\.com|"
                    r"sk-ecdsa-sha2-nistp256@openssh\.com) [A-Za-z0-9+/]+={0,2}( [^\r\n]*)?$")


class UnitError(ValueError):
    pass


class _Loader(yaml.SafeLoader):
    pass


def _mapping(loader, node, deep=False):
    seen = set()
    for k, _ in node.value:
        key = loader.construct_object(k, deep=deep)
        if key in seen:
            raise UnitError(f"key {key!r} appears twice")
        seen.add(key)
    return loader.construct_mapping(node, deep)


_Loader.add_constructor(yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG, _mapping)


def _printable(v, multiline=False):
    for ch in v:
        o = ord(ch)
        if o > 0x7E or (o < 0x20 and not (multiline and ch in "\r\n")):
            return False
    return True


def _check(key, v):
    """None when the value is valid, else the reason (never the value)."""
    if key == "name":
        return None if re.fullmatch(r"[a-z0-9][a-z0-9-]{0,30}", v) else "not [a-z0-9-], 1 to 31 characters"
    if key == "api_key":
        try:
            raw = base64.b64decode(v, validate=True)
        except ValueError:
            return "not base64"
        if len(raw) != 32:
            return "not a 32-byte key"
        if raw == bytes(32):
            return "the all-zero key"
        return None
    if key == "mac":
        return None if re.fullmatch(r"([0-9a-f]{2}:){5}[0-9a-f]{2}", v) else "not aa:bb:cc:dd:ee:ff (lower case)"
    if not _printable(v, multiline=key in ("ssh_authorized_keys", "ssh_host_key")):
        return "control or non-ASCII character"
    if key == "web_username":
        if not 1 <= len(v) <= 31:
            return "1 to 31 characters"
        return "quote, comma, colon, space or backslash" if any(c in "\"',\\: " for c in v) else None
    if key in ("web_password", "ap_password"):
        return None if 8 <= len(v) <= 63 else "8 to 63 characters"
    if key == "ssh_username":
        return None if re.fullmatch(r"[a-z0-9_-]{1,31}", v) else "not [a-z0-9_-], 1 to 31 characters"
    if key == "ssh_password":
        return None if v == "" or 8 <= len(v) <= 63 else "empty or 8 to 63 characters"
    if key == "ssh_authorized_keys":
        if len(v) > 1535:
            return "longer than 1535 bytes"
        if v and not v.startswith(("ssh-", "ecdsa-")):  # the plug checks the first bytes of the whole value
            return "does not start with ssh- or ecdsa- (no blank line or sk- key first)"
        # As the plug reads them (ssh_console.cpp key_authorized_): lines split on \n only, a \r only at a line end
        # (CRLF), blank and # comment lines skipped.
        lines = v.split("\n")
        if any("\r" in x.removesuffix("\r") for x in lines):
            return "bare CR inside a line"
        lines = [x.removesuffix("\r") for x in lines if x.strip() and not x.lstrip(" \t").startswith("#")]
        return None if all(PUBKEY.match(x) for x in lines) else "a line is not an OpenSSH public key"
    if key == "ssh_host_key":
        if v == "":
            return None
        if len(v) > 1535:
            return "longer than 1535 bytes"
        t = v.rstrip()  # the plug checks the first bytes: no leading whitespace
        ok = t.startswith("-----BEGIN OPENSSH PRIVATE KEY-----") and t.endswith("-----END OPENSSH PRIVATE KEY-----")
        return None if ok else "not an OpenSSH private key"
    if key == "gotify_token":
        return None if re.fullmatch(r"[A-Za-z0-9._-]{1,127}", v) else "not [A-Za-z0-9._-], 1 to 127 characters"
    return "unknown key"


def load_unit(path, fields=KEYS):
    """The unit mapping; every key present as an exact string; the values of `fields` checked. Raises UnitError."""
    with open(path, encoding="utf-8") as f:
        try:
            u = yaml.load(f, Loader=_Loader)  # noqa: S506 - SafeLoader subclass
        except yaml.YAMLError as e:
            raise UnitError(f"{path}: not YAML ({type(e).__name__})") from None
    if not isinstance(u, dict):
        raise UnitError(f"{path}: not a mapping")
    unknown = [k for k in u if k not in KEYS and k not in OPTIONAL]
    if unknown:
        raise UnitError(f"{path}: unknown keys {', '.join(map(str, unknown))}")
    missing = [k for k in KEYS if k not in u]
    if missing:
        raise UnitError(f"{path}: missing {', '.join(missing)}")
    for k, v in u.items():
        if not isinstance(v, str):
            raise UnitError(f"{path}: {k} is not a string ({type(v).__name__}); quote it")
    for k in list(fields) + [k for k in OPTIONAL if k in u]:
        why = _check(k, u[k])
        if why is not None:
            raise UnitError(f"{path}: {k}: {why}")
    if set(fields) >= {"ssh_password", "ssh_authorized_keys"} and u["ssh_password"] == "" and \
            not u["ssh_authorized_keys"].strip():
        raise UnitError(f"{path}: ssh_password and ssh_authorized_keys both empty (no SSH login)")
    return u


def curl_quote(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


def main(argv):
    if len(argv) < 3 or argv[1] not in ("check", "get", "curl") or (argv[1] == "get") != (len(argv) == 4) or \
            (argv[1] != "get" and len(argv) != 3):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        if argv[1] == "check":
            load_unit(argv[2])
            return 0
        u = load_unit(argv[2], SCRIPT_KEYS)
    except (UnitError, OSError) as e:
        print(f"unit file: {e}", file=sys.stderr)
        return 1
    if argv[1] == "get":
        if argv[3] not in SCRIPT_KEYS + OPTIONAL:
            print(f"unit file: get {argv[3]}: not a script key", file=sys.stderr)
            return 2
        sys.stdout.write(u.get(argv[3], ""))
    else:
        sys.stdout.write(f'user = "{curl_quote(u["web_username"])}:{curl_quote(u["web_password"])}"\n')
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
