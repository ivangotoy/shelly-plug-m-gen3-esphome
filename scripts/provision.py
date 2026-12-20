#!/usr/bin/env python3
"""Provision one Plug M Gen3 with its own unit file.

Runs inside the ESPHome image (aioesphomeapi). Modes:
- default: connect with the unit key only (never the zero key), send the typed actions (web login, SSH login, SSH
  keys, SSH host key, access point password, Gotify token) and apply_unit. Every action answers success or the
  reason; one refusal stops the run. apply_unit is refused by the plug unless the relay is off and nothing is
  pending. Its answer only requests the restart: the plug restarts 1 s later if maintenance still holds (and,
  while an update check runs, the record with the planned restart is saved). The plug must then come back with a new
  boot (Uptime lower than before), "Commissioned" on, "Unit ID" = name (and the MAC of the unit file when it has one).
- --enroll: first key of a unit that has none. Only after the owner pressed the plug's button once while the relay
  is off (the plug opens its API to the all-zero key for 5 min then). Sets the unit key, reconnects with it,
  checks that the relay is off and continues as above.
- --clear-key: asks the unit to take its key off. Only for the unit's MAC, with the relay off, no storage fault and
  no start pending (checked first; the plug's key guard undoes a change outside maintenance). The plug acknowledges
  the request; the final key state is not read back.
- --repair-credentials: by hand only, alone (refused with any other provisioning flag). Only for the unit's MAC; sends
  the plug's repair_credentials action and prints its answer: when a bad credential selector, bank or legacy key
  refuses every apply, the plug rewrites its stored credentials from the set it reads now (no restart). "nothing to
  repair" when nothing is wrong. Same maintenance state as apply_unit.
The values are never printed. Usage:
  provision.py --unit /config/work/units/plugmg3.yaml --host 127.0.0.1 [--port 6053] [--no-apply] [--force]
               [--enroll | --clear-key | --repair-credentials]
A commissioned unit with the expected name is left alone unless --force is given. Nothing is sent (exit 1, also with
--force) when "Commissioned" is not read as on or off or "Unit ID" is not the unit's name.
"""

import argparse
import asyncio
import contextlib
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from unitfile import KEYS, UnitError, load_unit as _load_unit  # noqa: E402

from aioesphomeapi import ZERO_NOISE_PSK, APIClient  # noqa: E402

ACTIONS = (
    ("set_web_login", {"username": "web_username", "password": "web_password"}),
    ("set_ssh_login", {"username": "ssh_username", "password": "ssh_password"}),
    ("set_ssh_authorized_keys", {"keys": "ssh_authorized_keys"}),
    ("set_ssh_host_key", {"key": "ssh_host_key"}),
    ("set_ap_password", {"password": "ap_password"}),
    ("set_gotify_token", {"token": "gotify_token"}),
)
RESTART_WAIT = 120  # s, one monotonic deadline for the whole wait after apply_unit


def fail(msg):
    print(f"FAIL: {msg}")
    sys.exit(1)


def load_unit(path):
    try:
        return _load_unit(path)
    except (UnitError, OSError) as e:
        fail(str(e))


async def connect(host, port, psk, name, timeout=20):
    cli = APIClient(host, port, None, noise_psk=psk, expected_name=name, client_info="provision.py")
    await asyncio.wait_for(cli.connect(login=True), timeout)
    return cli


async def keyed(host, port, unit, wait=120):
    """Connected client with the unit key, retried while the plug starts, within `wait` s (monotonic). Never falls
    back to another key: a unit without its key is enrolled only with --enroll."""
    deadline = time.monotonic() + wait
    last = None
    for _ in range(max(1, wait // 5)):
        left = deadline - time.monotonic()
        if left <= 0:
            break
        try:
            return await connect(host, port, unit["api_key"], unit["name"], timeout=min(20, left))
        except Exception as e:  # noqa: BLE001 - retried until the deadline
            last = e
        await asyncio.sleep(5)
    fail(f"no session with the unit key within {wait} s ({type(last).__name__ if last else 'deadline'}); a unit "
         "without a key needs --enroll after a button press on the plug")


async def enroll(host, port, unit):
    """The zero key only here, only for a unit whose API the owner opened with the button (5 min)."""
    try:
        cli = await connect(host, port, ZERO_NOISE_PSK, unit["name"])
    except Exception as e:  # noqa: BLE001
        fail(f"no enrollment session ({type(e).__name__}): press the plug's button once with the relay off, "
             "then run again within 5 min")
    info = await cli.device_info()
    if not info.api_encryption_provisionable:
        await cli.disconnect()
        fail("the unit does not accept a first key")
    check_mac(info, unit)
    ok = await cli.noise_encryption_set_key(unit["api_key"].encode())  # the unit base64-decodes it
    await cli.disconnect()
    if not ok:
        fail("the unit refused the new key")
    print("unit key set")
    await asyncio.sleep(2)


def check_mac(info, unit):
    mac = (info.mac_address or "").lower()
    want = unit.get("mac")
    if want and mac != want:
        fail(f"the unit's MAC {mac} is not the MAC of the unit file")
    if "-" in unit["name"] and not mac.replace(":", "").endswith(unit["name"].rsplit("-", 1)[1]):
        fail(f"the unit's MAC {mac} does not match the name {unit['name']}")


async def states(cli, names, wait=15):
    entities, _ = await cli.list_entities_services()
    keys = {e.key: e.name for e in entities if e.name in names}
    got = {}
    done = asyncio.Event()

    def on_state(s):
        n = keys.get(s.key)
        if n is not None and hasattr(s, "state") and not getattr(s, "missing_state", False):
            got[n] = s.state
            if len(got) == len(keys):
                done.set()

    cli.subscribe_states(on_state)
    try:
        await asyncio.wait_for(done.wait(), wait)
    except TimeoutError:
        pass
    return got


async def call(cli, svc, data):
    r = await cli.execute_service(svc, data, return_response=True)
    if r is None or not r.success:
        fail(f"{svc.name}: refused ({getattr(r, 'error_message', '') or 'no answer'})")


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--unit", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--port", type=int, default=6053)
    ap.add_argument("--no-apply", action="store_true", help="set the values, do not restart the plug")
    ap.add_argument("--force", action="store_true", help="send the values also to a commissioned unit")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--enroll", action="store_true", help="first key, after a button press on the plug")
    mode.add_argument("--clear-key", action="store_true", help="take the unit key off (maintenance state)")
    mode.add_argument("--repair-credentials", action="store_true",
                      help="rewrite the stored credentials from the set the plug reads (maintenance state)")
    a = ap.parse_args()
    if a.repair_credentials and (a.no_apply or a.force):
        fail("--repair-credentials takes no other provisioning flag")
    unit = load_unit(a.unit)
    if a.repair_credentials:
        cli = await keyed(a.host, a.port, unit, wait=30)
        try:
            check_mac(await cli.device_info(), unit)
            _, services = await cli.list_entities_services()
            svc = next((s for s in services if s.name == "repair_credentials"), None)
            if svc is None:
                fail("the plug has no action repair_credentials (old image?)")
            r = await cli.execute_service(svc, {}, return_response=True)
        finally:
            await cli.disconnect()
        why = getattr(r, "error_message", "") or ""
        if r is not None and r.success:
            print("repair_credentials: credentials rewritten from the set the plug reads (no restart)")
        elif why == "nothing to repair":
            print("repair_credentials: nothing to repair")
        else:
            fail(f"repair_credentials: refused ({why or 'no answer'})")
        return
    if a.clear_key:
        cli = await keyed(a.host, a.port, unit, wait=30)
        try:
            check_mac(await cli.device_info(), unit)
            # The plug's key guard puts the key back outside maintenance; an image without "Start pending" refuses.
            need = {"Relay", "Storage fault", "Start pending"}
            got = await states(cli, need)
            if any(got.get(k) is not False for k in need):
                fail("key clear refused: needs the relay off, no storage fault and no start pending ("
                     + ", ".join(f"{k} {got.get(k)}" for k in sorted(need)) + ")")
            ok = await cli.noise_encryption_set_key(b"")  # empty key: the unit clears its saved key (api_connection.cpp)
        finally:
            await cli.disconnect()
        if not ok:
            fail("the unit refused to clear its key")
        print("clear request accepted, final key state unverified")
        return
    if a.enroll:
        await enroll(a.host, a.port, unit)
    cli = await keyed(a.host, a.port, unit)
    check_mac(await cli.device_info(), unit)
    got = await states(cli, {"Commissioned", "Unit ID", "Uptime", "Relay"})
    if a.enroll and got.get("Relay") is not False:
        # apply_unit needs the relay off; a new unit is enrolled with the relay off (the button press opened the API).
        await cli.disconnect()
        fail("enrollment: the relay is not off")
    # A state read that timed out gives only part of the states: no value is sent on an unknown commissioning state
    # or Unit ID, also with --force (a new unit publishes "Commissioned" off and its name as "Unit ID").
    if type(got.get("Commissioned")) is not bool or got.get("Unit ID") != unit["name"]:
        await cli.disconnect()
        fail(f"commissioning state unknown or Unit ID not {unit['name']} (Commissioned {got.get('Commissioned')}, "
             f"Unit ID {got.get('Unit ID')}), no values sent")
    if not a.force and got["Commissioned"]:
        await cli.disconnect()
        print(f"unit {unit['name']} already commissioned (--force sends the values again)")
        return
    _, services = await cli.list_entities_services()
    by_name = {s.name: s for s in services}
    for action, args in ACTIONS + (("apply_unit", {}),):
        if by_name.get(action) is None:
            await cli.disconnect()
            fail(f"the plug has no action {action} (old image?)")
    for action, args in ACTIONS:
        await call(cli, by_name[action], {arg: unit[key] for arg, key in args.items()})
        print(f"{action}: done")
    if a.no_apply:
        await cli.disconnect()
        print("values saved on the plug; they act after apply_unit")
        return
    uptime = got.get("Uptime")
    if not isinstance(uptime, float) or not math.isfinite(uptime) or uptime < 0:
        await cli.disconnect()
        fail("Uptime unknown: a restart could not be proven, apply_unit not sent")
    t0 = time.monotonic()
    await call(cli, by_name["apply_unit"], {})
    await cli.disconnect()
    print("apply_unit accepted: restart requested (the plug restarts in 1 s if maintenance still holds)")
    deadline = t0 + RESTART_WAIT

    # The whole read after apply_unit (connect, device info, states) is bounded by the time left and retried on any
    # error; apply_unit is never sent again, and an identity mismatch (check_mac) ends the run outside the retry.
    async def read_boot():
        session = await connect(a.host, a.port, unit["api_key"], unit["name"])
        try:
            info = await session.device_info()
            return info, await states(session, {"Commissioned", "Unit ID", "Uptime"})
        finally:
            # Also bounded: after the read is cancelled at the deadline, its close gets at least 1 s more, then the
            # run ends; a close that times out is not an error of the read.
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(session.disconnect(), max(1.0, deadline - time.monotonic()))

    while (left := deadline - time.monotonic()) > 0:
        await asyncio.sleep(min(5, left))
        left = deadline - time.monotonic()
        if left <= 0:
            break
        try:
            info, got = await asyncio.wait_for(read_boot(), left)
        except Exception:  # noqa: BLE001 - retry only the read
            continue
        if time.monotonic() >= deadline:
            break
        check_mac(info, unit)
        up = got.get("Uptime")
        # A new boot only when its uptime is below both the uptime read before apply (an old boot's value never
        # falls) and the time since apply (the boot began after it). Unknown values never count as a restart.
        restarted = (isinstance(up, float) and math.isfinite(up) and up >= 0
                     and up < uptime and up < time.monotonic() - t0)
        if not restarted:
            continue
        if got.get("Commissioned") is True and got.get("Unit ID") == unit["name"]:
            print(f"unit {unit['name']} commissioned (new boot, uptime {up:.0f} s)")
            return
        fail(f"after the restart: Commissioned {got.get('Commissioned')}, Unit ID {got.get('Unit ID')}")
    fail(f"the plug did not come back with a new boot and the unit key within {RESTART_WAIT} s")


if __name__ == "__main__":
    asyncio.run(main())
