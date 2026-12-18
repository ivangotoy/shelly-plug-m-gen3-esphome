# The upload gate in the generated source (components/ota_key_required): in setup() of main.cpp the gate is created,
# registered, bound to the native upload and given both admission callbacks, and the safe-mode callback is added, all
# before safe mode's early return; the native upload is registered before it, the API after it (then the gate gets
# the API); no setup priority is changed there. defines.h has the encryption, noise, web upload and safe-mode
# callback defines and no GPIO hold; the gate, native upload, web upload and API keep their setup priorities.
# Without an argument: the check against a small fixture and six broken copies of it (each must be refused), in the
# host tests. With the build cache's src directory: also the generated files (scripts/build.sh, after the compile).
from pathlib import Path
import re, sys

def need(ok):
    if not ok:
        raise ValueError

def clean(s):
    # Generated C++ for this project. Mask literals before removing comments.
    pat = r'''"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|//[^\n]*|/\*.*?\*/|^\s*#line[^\n]*'''
    return re.sub(r'\s+', '', re.sub(pat, ' ', s, flags=re.S|re.M))

def check(s):
    t=clean(s)
    need(t.count('voidsetup(){')==1)
    t,sep,_=t.split('voidsetup(){')[1].partition('App.setup();')
    need(sep)
    def one(p):
        matches=list(re.finditer(p,t))
        need(len(matches)==1)
        return matches[0]
    cut=one(r'if\(\w+->should_enter_safe_mode\([^;]*?\)\)\{?return;').start()
    g=one(r'new\((\w+)\)(?:esphome::)?ota_key_required::OtaGate\(')
    gate=g[1]
    def reg(x):
        return one(r'App\.register_component_\('+x+r'(?:,\d+)?\);').start()
    def call(x):
        return one(gate+'->'+x).start()
    need(g.start()<reg(gate)<call(r'set_ota\(ota_native\);')<cut)
    need(reg('ota_native')<cut<reg('api_server'))
    need(one(r'\w+->add_on_safe_mode_callback\(').start()<cut)
    for fn,body in [('set_admit','ota_admit'),('set_api_admit','api_admit')]:
        need(call(fn+r'\([^{}]*\{returnplugext::'+body+r'\(\);\}\);')<cut)
    need(reg('api_server')<call(r'set_api\(api_server\);'))
    need(not re.search(r'(?:'+gate+r'|ota_native|api_server)->set_setup_priority\(',t))

def cache(path):
    src=Path(path)
    check((src/'main.cpp').read_text())
    d=(src/'esphome/core/defines.h').read_text()
    ids=set(re.findall(r'^\s*#define\s+(\w+)',d,re.M))
    need({'USE_OTA_ENCRYPTION_REQUIRED','USE_OTA_ENCRYPTION_PROVISIONED','USE_API_NOISE',
          'USE_WEBSERVER_OTA','USE_SAFE_MODE_CALLBACK'}<=ids and 'USE_GPIO_HOLD' not in ids)
    def comp(f):
        return clean((src/'esphome/components'/f).read_text())
    need('returnsetup_priority::AFTER_WIFI+1.0f;' in comp('ota_key_required/ota_gate.h'))
    need('add_handler_without_auth(newUploadRefuse())' in comp('ota_key_required/ota_gate.cpp'))
    for f in ['web_server/ota/ota_web_server.h','esphome/ota/ota_esphome.cpp','api/api_server.h']:
        need('returnsetup_priority::AFTER_WIFI;' in comp(f))

def fixture():
    s="""void setup(){
    App.register_component_(ota_native,1);
    new(g) ota_key_required::OtaGate();
    App.register_component_(g,2);
    g->set_ota(ota_native);
    g->set_admit([]()->bool{return plugext::ota_admit();});
    g->set_api_admit([]()->bool{return plugext::api_admit();});
    sm->add_on_safe_mode_callback(cb);
    if (sm->should_enter_safe_mode(10,20,30,true)) return;
    App.register_component_(api_server);
    g->set_api(api_server);
    App.setup();}"""
    check(s)
    for x in ['App.register_component_(g,2);','g->set_ota(ota_native);',
              'sm->add_on_safe_mode_callback(cb);','g->set_api(api_server);',
              'return plugext::ota_admit();','return plugext::api_admit();']:
        b=s.replace(x,'/*'+x+'*/')
        if 'register_component_' in x:
            b=b.replace('App.setup();',x+'App.setup();')
        try: check(b)
        except ValueError: continue
        raise ValueError

try:
    fixture()
    if len(sys.argv)>1: cache(sys.argv[1])
except Exception:
    sys.exit("FAIL generated gate")
print("PASS generated gate" if len(sys.argv)>1 else "PASS gate fixture")
print("passed 1 failed 0")
