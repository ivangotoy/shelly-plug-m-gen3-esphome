from pathlib import Path
import asyncio, base64, json, os, runpy, shutil, subprocess, sys, tempfile, time, types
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
    # Stand-ins for node, cmake and promtool (this nested run only): the tool checks pass on any host, so the run reaches
    # the broken test binary and must fail there.
    for stub in ("node", "cmake", "promtool"):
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
    # --repair-credentials: by itself only (any other provisioning flag is refused before a session); the unit's MAC
    # first, then only the plug's repair_credentials action, whose answer is printed; no setter, no apply_unit.
    for kind,answer in (("done",(True,"")),("nothing",(False,"nothing to repair")),("refused",(False,"the relay is on")),
                        ("mac",(True,"")),("no_apply",None),("force",None),("enroll",None),("clear",None)):
        client=AsyncMock()
        client.device_info.return_value=types.SimpleNamespace(mac_address="bb" if kind=="mac" else "aa")
        client.list_entities_services.return_value=([],[types.SimpleNamespace(name=n) for n in
                                                         ("set_web_login","apply_unit","repair_credentials")])
        if answer: client.execute_service.return_value=types.SimpleNamespace(success=answer[0],error_message=answer[1])
        extra={"no_apply":["--no-apply"],"force":["--force"],"enroll":["--enroll"],"clear":["--clear-key"]}.get(kind,[])
        keyed=AsyncMock(return_value=client)
        log=io.StringIO(); code=0
        with patch.dict(p["main"].__globals__,load_unit=lambda _:{"mac":"aa","name":"u"},keyed=keyed), \
             patch.object(sys,"argv",["p","--unit","f","--host","h","--repair-credentials",*extra]), \
             contextlib.redirect_stdout(log),contextlib.redirect_stderr(io.StringIO()):
            try: asyncio.run(p["main"]())
            except SystemExit as e: code=e.code or 0
        out=log.getvalue()
        sent=[c.args[0].name for c in client.execute_service.await_args_list]
        if kind=="done": ok=code==0 and sent==["repair_credentials"] and "repair_credentials: credentials rewritten" in out
        elif kind=="nothing": ok=code==0 and sent==["repair_credentials"] and "repair_credentials: nothing to repair" in out
        elif kind=="refused": ok=code==1 and sent==["repair_credentials"] and "the relay is on" in out
        elif kind=="mac": ok=code==1 and sent==[] and client.disconnect.await_count==1
        else: ok=code!=0 and keyed.await_count==0 and sent==[]
        expect("repair_credentials_flag_"+kind,ok)
    # --enroll: the keyless session sends the unit key as given (the plug base64-decodes it) and ends with it (the plug closes it with the provisioning window); every
    # action and apply_unit go over a new session with the unit key, and the restart is read over another new session
    # with the unit key. A client is never used after it is disconnected; the fake clock moves only in sleep.
    sessions=[]; clock=[0.0]; applied=[]
    class Client:
        def __init__(self,key): self.key,self.open,self.calls=key,True,[]
        def _use(self,what):
            if not self.open: raise ConnectionError(what+" on a closed session")
            self.calls.append(what)
        async def device_info(self):
            self._use("device_info")
            return types.SimpleNamespace(mac_address="aa:bb:cc:dd:ee:ff",api_encryption_provisionable=True)
        async def noise_encryption_set_key(self,key): self._use("set_key"); self.set_to=key; return True
        async def list_entities_services(self):
            self._use("list")
            return [],[types.SimpleNamespace(name=n) for n,_ in p["ACTIONS"]+(("apply_unit",{}),)]
        async def execute_service(self,svc,data,return_response=True):
            self._use(svc.name)
            if svc.name=="apply_unit": applied.append(1)
            return types.SimpleNamespace(success=True)
        async def disconnect(self): self.open=False
    async def fconnect(h,port,key,name,timeout=20):
        if any(c.open for c in sessions): raise AssertionError("a session is still open")
        sessions.append(Client(key)); return sessions[-1]
    async def fstates(cli,names,wait=15):
        cli._use("states")
        # The plug names itself at boot and publishes "Unit ID" also before it is commissioned (plug_ext.h unit_boot).
        return {"Commissioned":bool(applied),"Unit ID":"u","Uptime":1.0 if applied else 1000.0,
                "Relay":False}
    async def fsleep(t): clock[0]+=t
    log=io.StringIO()
    with patch.dict(p["main"].__globals__,load_unit=lambda _:dict(unit),connect=fconnect,states=fstates,
                    time=types.SimpleNamespace(monotonic=lambda:clock[0])), \
         patch.object(p["main"].__globals__["asyncio"],"sleep",fsleep), \
         patch.object(sys,"argv",["p","--unit","f","--host","h","--enroll"]),contextlib.redirect_stdout(log):
        try: asyncio.run(p["main"]()); err=None
        except (SystemExit,Exception) as e: err=e
    keys=[c.key for c in sessions]
    expect("provision reconnects with the unit key after the first key and after apply",
           err is None and keys==[mod.ZERO_NOISE_PSK,unit["api_key"],unit["api_key"]]
           and sessions[0].calls==["device_info","set_key"] and sessions[0].set_to==unit["api_key"].encode()
           and "apply_unit" in sessions[1].calls
           and "set_key" not in sessions[1].calls+sessions[2].calls
           and sessions[2].calls==["device_info","states"] and not any(c.open for c in sessions)
           and "unit u commissioned (new boot" in log.getvalue())
    # The answer of apply_unit only requests the restart (the plug cancels it when maintenance no longer holds 1 s
    # later or the update check record cannot be saved); the new boot read afterwards is the proof.
    expect("provision reports the apply as a requested restart",
           "apply_unit accepted: restart requested (the plug restarts in 1 s if maintenance still holds)"
           in log.getvalue() and "the plug restarts\n" not in log.getvalue())
    for case in ("late", "retry", "negative", "nan_before"):
        applied.clear(); sessions.clear(); clock[0]=0
        async def sample(cli,names,wait=15):
            got=await fstates(cli,names,wait)
            if applied:
                if case=="retry" and len(sessions)==2: raise ConnectionError
                if case=="late": clock[0]=p["RESTART_WAIT"]+1
                if case=="negative": got["Uptime"]=-1.0
            elif case=="nan_before": got["Uptime"]=float("nan")
            return got
        with patch.dict(p["main"].__globals__,load_unit=lambda _:dict(unit),connect=fconnect,states=sample,
                        time=types.SimpleNamespace(monotonic=lambda:clock[0])), \
             patch.object(asyncio,"sleep",fsleep),patch.object(sys,"argv",["p","--unit","f","--host","h"]), \
             contextlib.redirect_stdout(io.StringIO()):
            try: asyncio.run(p["main"]()); code=0
            except SystemExit as e: code=e.code
            except ConnectionError: code=2
        expect("proof_"+case, code==(0 if case=="retry" else 1) and not any(c.open for c in sessions)
               and len(applied)==(0 if case=="nan_before" else 1))
    # A read after apply_unit whose state read and then its disconnect never return: the run still ends near the
    # deadline (real time here; the guard of 5 s stands for a run that never ends).
    applied.clear(); sessions.clear()
    class Stuck(Client):
        async def disconnect(self):
            if getattr(self,"stuck",False): await asyncio.Event().wait()
            self.open=False
    async def sconnect(h,port,key,name,timeout=20):
        sessions.append(Stuck(key)); return sessions[-1]
    async def sstates(cli,names,wait=15):
        if applied: cli.stuck=True; await asyncio.Event().wait()
        return await fstates(cli,names,wait)
    real_sleep=asyncio.sleep
    async def nosleep(t): await real_sleep(0)
    with patch.dict(p["main"].__globals__,load_unit=lambda _:dict(unit),connect=sconnect,states=sstates,
                    RESTART_WAIT=0.5), \
         patch.object(asyncio,"sleep",nosleep),patch.object(sys,"argv",["p","--unit","f","--host","h"]), \
         contextlib.redirect_stdout(io.StringIO()):
        t=time.monotonic()
        try: asyncio.run(asyncio.wait_for(p["main"](),5)); code=0
        except SystemExit as e: code=e.code
        except asyncio.TimeoutError: code=None
        took=time.monotonic()-t
    expect("proof_stuck_read_ends_at_the_deadline", code==1 and len(applied)==1 and took<3)
    # No value is sent unless "Commissioned" is known and "Unit ID" is the unit's name (a state read that timed out
    # gives only part of them); --force does not lift that. A known commissioned unit is left alone unless --force.
    for label,snapshot,extra in (("missing_commissioned",{"Unit ID":"u"},[]),
                                 ("missing_unit_id",{"Commissioned":False},[]),
                                 ("wrong_unit_id",{"Commissioned":False,"Unit ID":"v"},[]),
                                 ("force_missing_commissioned",{"Unit ID":"u"},["--force"]),
                                 ("commissioned",{"Commissioned":True,"Unit ID":"u"},[]),
                                 ("force_commissioned",{"Commissioned":True,"Unit ID":"u"},["--force"])):
        client=Client(unit["api_key"])
        log=io.StringIO(); code=0
        with patch.dict(p["main"].__globals__,load_unit=lambda _:dict(unit),keyed=AsyncMock(return_value=client),
                        states=AsyncMock(return_value=dict(snapshot,Uptime=1000.0,Relay=False))), \
             patch.object(sys,"argv",["p","--unit","f","--host","h","--no-apply",*extra]),contextlib.redirect_stdout(log):
            try: asyncio.run(p["main"]())
            except SystemExit as e: code=e.code
        if label=="force_commissioned":
            ok=code in (0,None) and client.calls[-1]==p["ACTIONS"][-1][0] and "apply_unit" not in client.calls
        elif label=="commissioned":
            ok=code in (0,None) and client.calls==["device_info"] and "already commissioned" in log.getvalue()
        else:
            ok=(code==1 and client.calls==["device_info"] and not client.open
                and "commissioning state unknown or Unit ID not" in log.getvalue())
        expect("provision_state_"+label,ok)
    # A state the plug marks missing is no value (the flag of the native API's state messages).
    client=AsyncMock()
    client.list_entities_services.return_value=([types.SimpleNamespace(key=1,name="Commissioned")],[])
    client.subscribe_states=lambda send: send(types.SimpleNamespace(key=1,state=False,missing_state=True))
    expect("provision_missing_state_is_unknown",asyncio.run(p["states"](client,{"Commissioned"},wait=0.001))=={})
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
# The CI workflow this check reads is private and not in this copy: the check is skipped with its reason, run.sh
# shows the SKIP line and counts it neither as passed nor as failed.
print("SKIP transfer receipt gate: the CI workflow it reads is not in this tree (private CI workflow)")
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
mem=[r for g in rules["groups"] for r in g["rules"] if r.get("alert")=="ShellyPlugMemoryLow"]
floors=[("Free heap",49152),("Largest free block",32768),("Lowest task stack",1024)]
# Exactly these three job-scoped terms joined by "or" (whitespace runs and order free): another operator, comparison or job
# fails here as well as in the promtool test.
terms={'(esphome_sensor_value{job="shelly-plug-m-gen3",name="%s"} < %d)' % item for item in floors}
expect("memory_warning",len(mem)==1 and mem[0].get("for")=="2m" and
       sorted(" ".join(mem[0]["expr"].split()).split(" or "))==sorted(terms))
expect("idle_checkpoint",1199<=limit<1260 and r.get("for")=="1m")
print("failed",len(bad))
raise SystemExit(bool(bad))
