from pathlib import Path
import asyncio, base64, json, os, runpy, shutil, subprocess, sys, tempfile, types
from unittest.mock import patch
import yaml
bad=[]
def expect(name, ok):
    print("PASS" if ok else "FAIL",name)
    if not ok: bad.append(name)
def put(path, text):
    path.write_text(text)
    path.chmod(0o700)
with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    shim=root/"bin"
    shim.mkdir()
    for folder in ["tests","scripts","work"]:
        shutil.copytree(folder,root/folder,ignore=shutil.ignore_patterns(
            ".esphome","units","secrets.yaml","__pycache__"))
    env=dict(PATH=str(shim)+":/usr/bin:/bin",HOME=tmp,UNIT="u",TRACE=str(root/"trace"))
    put(shim/"g++",r'''#!/bin/sh
while [ "$1" != "-o" ]; do shift; done
printf '%s\n' '#!/bin/sh' 'false' > "$2"
chmod 700 "$2"
''')
    def run(file,*args,**kw):
        return subprocess.run(["bash",file,*args],cwd=root,env={**env,**kw},
                              capture_output=True,text=True,timeout=12)
    # Stand-ins for node and promtool (this nested run only): the tool checks pass on any host, so the run reaches
    # the broken test binary and must fail there.
    for stub in ("node", "promtool"):
        put(shim/stub, "#!/bin/sh\nfalse\n")
    out = run("tests/run.sh")
    expect("subprocess failure propagates", out.returncode != 0 and
           "FAIL program_test_logic: exit status 1" in out.stdout)
    mod=types.ModuleType("aioesphomeapi")
    mod.APIClient=mod.BinarySensorState=mod.TextSensorState=object
    mod.ZERO_NOISE_PSK=base64.b64encode(bytes(32)).decode()
    with patch.dict(sys.modules,{"aioesphomeapi":mod}):
        p=runpy.run_path("scripts/provision.py")
    unit={k:"fixture" for k in p["KEYS"]}
    unit.update(name="u",api_key=base64.b64encode(bytes(range(32))).decode())
    uf=root/"work/units/u.yaml"
    uf.parent.mkdir(exist_ok=True)
    for tag,change in [("zero",dict(api_key=mod.ZERO_NOISE_PSK)),
                       ("boolean",dict(web_password=False))]:
        uf.write_text(yaml.safe_dump(dict(unit,**change)))
        try: p["load_unit"](uf)
        except (SystemExit,ValueError,TypeError): expect("unit file refuses "+tag,True)
        else: expect("unit file refuses "+tag,False)
    attempts=[]
    async def connect(h,port,key,name,timeout=20):
        attempts.append(key)
        raise TimeoutError
    async def noop(*args): pass
    with patch.dict(p["keyed"].__globals__,connect=connect),patch.object(asyncio,"sleep",noop):
        try: asyncio.run(p["keyed"]("stub",1,unit,wait=5))
        except (SystemExit,TimeoutError): pass
    expect("no automatic bootstrap",attempts==[unit["api_key"]])
    uf.write_text(yaml.safe_dump(unit))
    # --clear-key: the unit's MAC first, then the relay off, no storage fault and no start pending (the plug's key
    # guard would put the key back otherwise); the request is sent once and reported as accepted only.
    from unittest.mock import AsyncMock
    import contextlib, io
    for kind in ("mac","dirty","pending","clean"):
        client=AsyncMock()
        client.device_info.return_value=types.SimpleNamespace(mac_address="bb" if kind=="mac" else "aa")
        client.noise_encryption_set_key.return_value=True
        state={"Relay":False,"Storage fault":kind=="dirty","Start pending":kind=="pending"}
        log=io.StringIO()
        with patch.dict(p["main"].__globals__,load_unit=lambda _:{"mac":"aa","name":"u"},
                        keyed=AsyncMock(return_value=client),states=AsyncMock(return_value=state)), \
             patch.object(sys,"argv",["p","--unit","f","--host","h","--clear-key"]),contextlib.redirect_stdout(log):
            try: asyncio.run(p["main"]())
            except SystemExit: pass
        expect("clear_"+kind,client.noise_encryption_set_key.await_count==int(kind=="clean")
               and "unit key cleared" not in log.getvalue()
               and (kind!="clean" or "clear request accepted" in log.getvalue()))
    login=root/"login"
    login.write_text("demo:fixture\n")
    with patch.dict(os.environ,LOGIN_FILE=str(login),PLUG_URL="http://example.invalid"):
        a=runpy.run_path("deploy/nginx/shelly-plug-digest.py")
    seen=[]
    def upstream(*args):
        seen.append(args)
        return 200,"text/plain",b""
    H=a["Handler"]
    h=object.__new__(H)
    h.command="POST"
    h.path="/confirm?action=off&nonce=0000000000000001"
    h.headers={}
    h.send_response=h.send_header=h.end_headers=lambda *args:None
    import io
    h.wfile=io.BytesIO()
    with patch.dict(H.relay.__globals__,ask=upstream): h.relay()
    expect("adapter blocks off",not seen)
expect("no process scan",all("pgrep -x ssh" not in Path("scripts/"+n+".sh").read_text()
                              for n in ["upload","verify"]))
# monitoring_check.py: an internal entity has no series (the metrics handler leaves it out), so a selector of it is
# refused; the shipped dashboard passes.
with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    for f in ["work/plugm-full.yaml","work/components/prometheus/prometheus_handler.cpp","tests/monitoring_check.py",
              "deploy/grafana/shelly-plug-dashboard.json","deploy/prometheus/shelly-plug-rules.yml",
              "deploy/prometheus/shelly-plug-inventory.yml"]:
        (root/f).parent.mkdir(parents=True,exist_ok=True)
        shutil.copyfile(f,root/f)
    mon=lambda: subprocess.run([sys.executable,"tests/monitoring_check.py"],cwd=root,capture_output=True,text=True)
    plain=mon()
    dash=root/"deploy/grafana/shelly-plug-dashboard.json"
    dash.write_text(dash.read_text().replace(r'name=\"Relay\"',r'name=\"Relay output\"',1))
    hidden=mon()
    expect("internal_entity_refused",plain.returncode==0 and hidden.returncode==1 and
           "'Relay output' is no switch entity" in hidden.stdout)
rules=yaml.safe_load(Path("deploy/prometheus/shelly-plug-rules.yml").read_text())
expr=next(r["expr"] for g in rules["groups"] for r in g["rules"] if r["alert"]=="ShellyPlugNotScraped")
expect("per-target absence",'job="shelly-plug-m-gen3"' in expr and "unless" in expr)
r=next(r for g in rules["groups"] for r in g["rules"] if r["alert"]=="ShellyPlugCheckpointStale")
import re
limit=int(re.search(r"> (\d+)$",r["expr"])[1])
expect("idle_checkpoint",1199<=limit<1260 and r.get("for")=="1m")
print("failed",len(bad))
raise SystemExit(bool(bad))
