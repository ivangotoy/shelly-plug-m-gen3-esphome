# The upload gate in the generated source (components/ota_key_required): in setup() of main.cpp the gate is created,
# registered, bound to the native upload and given both admission callbacks, and the safe-mode callback is added, all
# before safe mode's early return; the native upload is registered before it, the API after it (then the gate gets
# the API); no setup priority is changed there. setup() registers one safe-mode callback (whatever the receiver), a
# function name, which is defined once (`static void name() {`) and whose body calls plugext::safe_mode_entered()
# exactly once (a comment does not count) as its first statement, wrapped only in bare blocks and a lambda that is
# invoked at once (`[]()->void{...}();`); other statements may follow it. The file registers no other safe-mode
# callback; setup() and the callback body hold no preprocessor directive but #line, setup() names the callback only in
# the registration, and no #define or #undef anywhere names the callback, safe_mode_entered, add_on_safe_mode_callback
# or plugext. defines.h has the encryption, noise, web
# upload and safe-mode callback defines and no GPIO hold; the gate, native upload, web upload and API keep their setup
# priorities.
# Without an argument: the check against a small fixture and thirty-seven broken copies of it (each must be refused), in the
# host tests. With the build cache's src directory: also the generated files (scripts/build.sh, after the compile).
from pathlib import Path
import re, sys

def need(ok):
    if not ok:
        raise ValueError

def mask(s):
    # Generated C++ for this project. Mask literals before removing comments; #line directives go too.
    pat = r'''"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|//[^\n]*|/\*.*?\*/|^\s*#line[^\n]*'''
    return re.sub(pat, ' ', s, flags=re.S|re.M)

def clean(s):
    return re.sub(r'\s+', '', mask(s))

def fn_body(t,name):
    # The body of the one definition `static void name() {`; the forward declaration `static void name();` is not one.
    d=list(re.finditer(r'(?<!\w)staticvoid'+re.escape(name)+r'\(\)\{',t))
    need(len(d)==1)
    i=d[0].end()-1
    depth=0
    for j in range(i,len(t)):
        depth+={'{':1,'}':-1}.get(t[j],0)
        if depth==0:
            return t[i+1:j]
    need(False)

def check(s):
    full=t=clean(s)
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
    need(full.count('add_on_safe_mode_callback(')==1)
    m=one(r'\w+->add_on_safe_mode_callback\((\w+)\);')
    need(m.start()<cut)
    # In the text with its whitespace (`auto cb` is `autocb` after clean(), a directive starts a line): setup() and
    # the callback are defined once each (static or not, also with a trailing return type, so no twin in a namespace or behind an #if 0), neither inside
    # an #if, neither holds a preprocessor directive but #line (masked), setup() names the callback only in the
    # registration, and no #define or #undef anywhere names the callback or a name the check relies on.
    ms=mask(s)
    r=re.search(r'(?<!\w)void\s*setup\s*\(\s*\)\s*\{(.*?)App\s*\.\s*setup\s*\(\s*\)\s*;',ms,re.S)
    d=re.search(r'(?<!\w)static\s+void\s+'+m[1]+r'\s*\(\s*\)\s*\{',ms)
    need(r and d)
    for x in ('setup',m[1]):
        need(len(re.findall(r'(?<![\w:])'+x+r'\s*\(\s*(?:void\s*)?\)\s*(?:->[^;{}()]*)?\{',ms))==1)
    def depth(i):
        return sum(len(re.findall(r'^\s*(?:#|%:)\s*'+k,ms[:i],re.M))*v for k,v in (('if',1),('endif',-1)))
    need(depth(r.start())==0 and depth(d.start())==0)
    j=d.end()-1
    k=next(e for e in range(j,len(ms)+1) if e==len(ms) or ms[j:e+1].count('{')==ms[j:e+1].count('}'))
    need(not re.search(r'^\s*(?:#|%:)',r[1]+'\n'+ms[j:k],re.M))
    need(len(re.findall(r'(?<!\w)'+m[1]+r'(?!\w)',r[1]))==1)
    need(not re.search(r'^\s*(?:#|%:)\s*(?:define|undef)\s+(?:'+m[1]+r'|safe_mode_entered|add_on_safe_mode_callback|plugext)(?!\w)',
                       ms,re.M))
    body=fn_body(full,m[1])
    need(len(re.findall(r'(?<![\w:])plugext::safe_mode_entered\(\);',body))==1)
    # The call is the first statement: only bare blocks and an invoked lambda may wrap it.
    p=0
    while True:
        if body.startswith('{',p):
            p+=1
        elif body.startswith('[]()->void{',p):
            p+=len('[]()->void{')
            depth=0
            for j in range(p-1,len(body)):
                depth+={'{':1,'}':-1}.get(body[j],0)
                if depth==0:
                    break
            need(depth==0 and body.startswith('();',j+1))
        else:
            break
    need(body.startswith('plugext::safe_mode_entered();',p))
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
    s="""static void cb();
static void cb() {
  {
  []() -> void {
    #line 259 "/config/plugm-full.yaml"
    plugext::safe_mode_entered();
    #line 850 "/cache/data/build/plugmg3/src/main.cpp"
  }();
  }
}
void setup(){
    App.register_component_(ota_native,1);
    new(g) ota_key_required::OtaGate();
    App.register_component_(g,2);
    g->set_ota(ota_native);
    g->set_admit([]()->bool{return plugext::ota_admit();});
    g->set_api_admit([]()->bool{return plugext::api_admit();});
    // on_safe_mode: then: lambda: plugext::safe_mode_entered();
    sm->add_on_safe_mode_callback(cb);
    if (sm->should_enter_safe_mode(10,20,30,true)) return;
    App.register_component_(api_server);
    g->set_api(api_server);
    App.setup();}"""
    check(s)
    check(s.replace('    plugext::safe_mode_entered();\n','    plugext::safe_mode_entered();\n    plugext::noop();\n'))
    check(s.replace('    g->set_ota(ota_native);\n','    g->set_ota(ota_native);\n    int q = x % ::y;\n'))
    bad=[s.replace('plugext::safe_mode_entered();','plugext::noop();'),
         s.replace('callback(cb);','callback(other_fn);').replace('void setup(){',
                   'static void other_fn() {\n  plugext::noop();\n}\nvoid setup(){')]
    for x in ['sm->add_on_safe_mode_callback([]() { plugext::noop(); });','sm->add_on_safe_mode_callback(&other);']:
        bad.append(s.replace('sm->add_on_safe_mode_callback(cb);','sm->add_on_safe_mode_callback(cb);'+x))
    for x in ['App.register_component_(g,2);','g->set_ota(ota_native);',
              'sm->add_on_safe_mode_callback(cb);','g->set_api(api_server);',
              'return plugext::ota_admit();','return plugext::api_admit();','plugext::safe_mode_entered();']:
        b=s.replace(x,'/*'+x+'*/')
        if 'register_component_' in x:
            b=b.replace('App.setup();',x+'App.setup();')
        bad.append(b)
    call_line='    plugext::safe_mode_entered();\n'
    for x,y in [(call_line,'    if (x) { plugext::safe_mode_entered(); }\n'),(call_line,'    return;\n'+call_line),
                ('  }();','  };'),('  {\n  []()','  if (false) {\n  []()'),(call_line,'    plugext::noop();\n'+call_line),
                ('sm->add_on_safe_mode_callback(cb);',
                 'sm->add_on_safe_mode_callback(cb);App.get_safe_mode()->add_on_safe_mode_callback([]() {});'),
                ('sm->add_on_safe_mode_callback(cb);','sm->add_on_safe_mode_callback(cb);(*sm).add_on_safe_mode_callback(other);')]:
        need(x in s)
        bad.append(s.replace(x,y))
    # A registration outside setup(), a preprocessor directive other than #line in setup() or in the callback body, a
    # #define of a name the check relies on anywhere, a local name in setup() that hides the callback.
    reg_line='    sm->add_on_safe_mode_callback(cb);\n'
    for x,y in [('App.setup();}','App.setup();}\nvoid loop(){ sm->add_on_safe_mode_callback(other_fn); }'),
                ('void setup(){','void other(){ sm->add_on_safe_mode_callback(other_fn); }\nvoid setup(){'),
                (reg_line,'#if 0\n'+reg_line+'#endif\n'),
                (reg_line,'#define safe_mode_entered noop\n'+reg_line),
                (reg_line,'#define cb other_fn\n'+reg_line),
                (reg_line,'%:define cb other_fn\n'+reg_line),
                ('static void cb();','#define safe_mode_entered noop\nstatic void cb();'),
                ('void setup(){','#define cb other_fn\nvoid setup(){'),
                ('static void cb();','#undef plugext\nstatic void cb();'),
                (call_line,call_line+'    #define x_noop 1\n'),
                (reg_line,'    void(*cb)()=other_fn;\n'+reg_line),
                (reg_line,'    auto cb = &other_fn;\n'+reg_line),
                (reg_line,'%:if 0\n'+reg_line+'%:endif\n'),
                ('void setup(){','%:define cb other_fn\nvoid setup(){')]:
        need(x in s)
        bad.append(s.replace(x,y))
    # A twin of setup() or of the callback: the checked one behind #if 0 (also with a twin in another form after
    # #else) or in a namespace.
    cb_def=s[s.index('static void cb() {'):s.index('void setup(){')]
    bad+=[s.replace('void setup(){','#if 0\nvoid setup(){')+'\n#endif\nvoid setup(void){ App.setup(); }',
          s.replace(cb_def,'#if 0\n'+cb_def+'#endif\nvoid cb() { plugext::noop(); }\n'),
          s.replace(cb_def,'#if (0)\n'+cb_def+'#else\nauto cb() -> void { plugext::noop(); }\n#endif\n'),
          s.replace(cb_def,'namespace z {\nstatic void cb();\n'+cb_def+'}\nvoid cb() { plugext::noop(); }\n'),
          s.replace(cb_def,'namespace z {\n'+cb_def+'}\nauto cb() -> void { plugext::noop(); }\n')]
    for b in bad:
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
