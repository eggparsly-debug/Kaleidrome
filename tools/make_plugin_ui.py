#!/usr/bin/env python3
"""Builds Resources/ui/index.html (the plugin editor) from prototype/index.html.

The prototype is a self-contained browser app with its own WebAudio engine. Inside the plugin, the C++ engine
does the audio, so this script patches the page into an editor:
  * transport, demo tracks, file loading and Web MIDI are hidden (the DAW provides audio, tempo and MIDI)
  * a bridge talks to the plugin through JUCE's web view backend:
      page → plugin   state snapshots (preset format), macro moves and gestures, keyboard MIDI, settings
      plugin → page   initial state, then 30 frames/s of macro values, controller outputs, transport,
                      meter, spectra and waveforms (served to the page's drawing code as stand-in analysers)
  * fonts are served from the plugin instead of Google Fonts
Every patch is an exact-text replacement that must match once, so a prototype change that breaks a patch
fails loudly here instead of silently in the plugin.
"""
import pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
src = (ROOT / 'prototype' / 'index.html').read_text(encoding='utf-8')
h = src

def R(old, new, count=1):
    global h
    n = h.count(old)
    if n != count:
        sys.exit(f'make_plugin_ui: expected {count} match(es), found {n}:\n{old[:200]}')
    h = h.replace(old, new)

# ---------------------------------------------------------------- HTML and CSS
R('<link rel="preconnect" href="https://fonts.googleapis.com">\n<link href="https://fonts.googleapis.com/css2?family=Syne:wght@700;800&family=Manrope:wght@400;600;700&display=swap" rel="stylesheet">',
  '''<style>
@font-face{font-family:Syne;font-weight:700;src:url(syne-latin-700-normal.woff2) format('woff2')}
@font-face{font-family:Syne;font-weight:800;src:url(syne-latin-800-normal.woff2) format('woff2')}
@font-face{font-family:Manrope;font-weight:400;src:url(manrope-latin-400-normal.woff2) format('woff2')}
@font-face{font-family:Manrope;font-weight:600;src:url(manrope-latin-600-normal.woff2) format('woff2')}
@font-face{font-family:Manrope;font-weight:700;src:url(manrope-latin-700-normal.woff2) format('woff2')}
@font-face{font-family:Manrope;font-weight:800;src:url(manrope-latin-800-normal.woff2) format('woff2')}
.kd-hide{display:none!important}
body{-webkit-user-select:none;user-select:none}input,textarea,select{-webkit-user-select:text;user-select:text}
</style>''')
R('<button id="play" aria-pressed="false">Play</button>', '<button id="play" aria-pressed="false" class="kd-hide">Play</button>')
R('<select id="src" aria-label="Main source"></select>', '<select id="src" aria-label="Main source" class="kd-hide"></select>')
R('<label class="file"><button type="button" tabindex="-1">Load file…</button>', '<label class="file kd-hide"><button type="button" tabindex="-1">Load file…</button>')
R('<label class="fld">BPM <input type="number" id="bpm" min="40" max="240" step="0.1" value="120"></label>',
  '<label class="fld" title="Tempo comes from your DAW">BPM <input type="number" id="bpm" min="40" max="240" step="0.1" value="120" readonly style="width:64px"></label>')
R('<label class="fld">Volume <input type="range" id="vol"', '<label class="fld kd-hide">Volume <input type="range" id="vol"')
R('<div id="status">Press Play — the demo loop renders in your browser (120 BPM, D Dorian)</div>',
  '<div id="status">Kaleidrome processes the track it sits on — tempo and transport follow your DAW</div>')
R('<option value="demo">Demo track</option><option value="file">Audio file</option>', '<option value="sidechain">Sidechain input</option>')
R('<label class="file"><button type="button" tabindex="-1">Load source file…</button>', '<label class="file kd-hide"><button type="button" tabindex="-1">Load source file…</button>')
R('<button id="mconn">Connect MIDI</button>', '<button id="mconn" class="kd-hide">Connect MIDI</button>')

# ---------------------------------------------------------------- script patches
R('<script>\n{\nconst $ = s => document.querySelector(s);',
  '''<script>
{
// plugin bridge state (filled by the plugin; see the end of this script)
const KD={on:!!(window.__JUCE__&&window.__JUCE__.backend),sr:48000,beat0:0,beatAt:0,bpm:120,playing:false,lat:null,
 macros:[0,0,0,0,0,0,0,0],held:[0,0,0,0,0,0,0,0],drag:[],ctrl:[],vowel:[],meter:null,data:{},ready:false,initLoading:false,last:''};
const kdSR=()=>KD.on?KD.sr:(S.ctx?S.ctx.sampleRate:48000);
const $ = s => document.querySelector(s);''')
h = h.replace('(S.ctx?S.ctx.sampleRate:48000)', 'kdSR()')
h = re.sub(r'S\.ctx\.sampleRate', 'kdSR()', h)
R('const beatNow = () => S.playing?(S.ctx.currentTime-S.t0)*S.bpm/60:0;',
  'const beatNow = () => KD.on?(KD.playing?KD.beat0+(performance.now()-KD.beatAt)/1000*KD.bpm/60:KD.beat0):(S.playing?(S.ctx.currentTime-S.t0)*S.bpm/60:0);')
R('async function ensureAudio(){\n if(S.ctx)return;', 'async function ensureAudio(){\n if(KD.on||S.ctx)return;')
R('const ensureAll=async()=>{await ensureAudio();', 'const ensureAll=async()=>{if(KD.on)return;await ensureAudio();')
# meter: values come from the plugin
R(" if(!S.anL){$('#mtxt').textContent=latTxt;return;}\n if(!mL){mL=new Float32Array(2048);mR=new Float32Array(2048);}S.anL.getFloatTimeDomainData(mL);S.anR.getFloatTimeDomainData(mR);\n let pl=0,pr=0,sl=0,sr2=0,lr=0;for(let i=0;i<2048;i++){const a=mL[i],b=mR[i];pl=Math.max(pl,Math.abs(a));pr=Math.max(pr,Math.abs(b));sl+=a*a;sr2+=b*b;lr+=a*b;}",
  " let pl=0,pr=0,sl=0,sr2=0,lr=0;\n if(KD.on){if(!KD.meter){$('#mtxt').textContent=latTxt;return;}({pl,pr,sl,sr:sr2,lr}=KD.meter);}\n else{if(!S.anL){$('#mtxt').textContent=latTxt;return;}\n if(!mL){mL=new Float32Array(2048);mR=new Float32Array(2048);}S.anL.getFloatTimeDomainData(mL);S.anR.getFloatTimeDomainData(mR);\n for(let i=0;i<2048;i++){const a=mL[i],b=mR[i];pl=Math.max(pl,Math.abs(a));pr=Math.max(pr,Math.abs(b));sl+=a*a;sr2+=b*b;lr+=a*b;}}")
R(' const lat=rackLatency(),', ' const lat=KD.on&&KD.lat!=null?KD.lat:rackLatency(),')
# spectra keep drawing while the DAW is stopped (live input still flows)
R(' if(!S.an||!S.playing)return;\n if(!fdata)', ' if(!S.an||!(S.playing||KD.on))return;\n if(!fdata)')
R(" if(!s.an||!S.playing)return;const d=s.fd", " if(!s.an||!(S.playing||KD.on))return;const d=s.fd")
# macros and controllers: the plugin is authoritative
R('S.macros.forEach((m,i)=>{if(m.auto>=SRCK){m.v=srcVal(m.auto);drawKnob(i);return;}',
  'S.macros.forEach((m,i)=>{if(KD.on){if(!KD.drag[i]&&!(KD.held[i]>performance.now()))m.v=KD.macros[i];drawKnob(i);return;}if(m.auto>=SRCK){m.v=srcVal(m.auto);drawKnob(i);return;}')
R("slots.forEach(s=>{if(s.type!=='seq'||!S.playing)return;const t=cur(s,'target');",
  "slots.forEach(s=>{if(KD.on||s.type!=='seq'||!S.playing)return;const t=cur(s,'target');")
R(' runControllers(b,dt);\n', ' runControllers(b,dt);if(KD.on)kdCtrl();\n')
R("envf(s,b,dt){const st=s.cst||(s.cst={env:0,hold:0,hist:new Float32Array(200),hi:0,buf:new Float32Array(1024)});",
  "envf(s,b,dt){const st=s.cst||(s.cst={env:0,hold:0,hist:new Float32Array(200),hi:0,buf:new Float32Array(1024)});\n  if(KD.on){const v=(KD.ctrl[s.i]||[0])[0]||0;st.env=v;st.x=v;st.hist[st.hi]=v;st.hi=(st.hi+1)%st.hist.length;return[v];}")
R(' updMacroUI();renderRack();tempoAll();\n}', ' updMacroUI();renderRack();tempoAll();\n if(KD.on)kdAfterLoad();\n}')

# ---------------------------------------------------------------- bridge (runs after everything else is defined)
BRIDGE = r'''
// ================= plugin bridge =================
// messages go as UTF-8 JSON in base64 chunks of 2400 bytes (see PluginEditor.cpp for why)
let kdChunkId=0;const kdIn={},kdEnc=new TextEncoder(),kdDec=new TextDecoder();
function kdEmit(o){try{const u=kdEnc.encode(JSON.stringify(o)),n=Math.max(1,Math.ceil(u.length/2400)),id=++kdChunkId;
 for(let i=0;i<n;i++){const s=u.subarray(i*2400,(i+1)*2400);let b='';for(let k=0;k<s.length;k++)b+=String.fromCharCode(s[k]);window.__JUCE__.backend.emitEvent('kd',{t:'chunk',id,i,n,d:btoa(b)});}}catch(e){}}
function kdUnchunk(c,fn){const p=kdIn[c.id]||(kdIn[c.id]={n:c.n,parts:[],got:0});if(p.parts[c.i]==null){p.parts[c.i]=c.d;p.got++;}
 if(p.got===p.n){delete kdIn[c.id];const bs=p.parts.map(kdB64);let L=0;bs.forEach(x=>L+=x.length);const all=new Uint8Array(L);let o=0;bs.forEach(x=>{all.set(x,o);o+=x.length;});fn(JSON.parse(kdDec.decode(all)));}}
function kdB64(s){const b=atob(s),u=new Uint8Array(b.length);for(let i=0;i<b.length;i++)u[i]=b.charCodeAt(i);return u;}
// stand-in for an AnalyserNode, fed from plugin frames: spectra as 256 log-spaced dB points, waveforms as 512 samples
function kdAnalyser(key,fft){return{fftSize:fft,frequencyBinCount:fft/2,
 getFloatFrequencyData(a){const b=KD.data[key+'S'];if(!b){a.fill(-140);return;}const n=a.length,nyq=KD.sr/2,L=Math.log(nyq/20);
  for(let k=0;k<n;k++){const f=Math.max(20,k*nyq/n),j=Math.min(254.999,255*Math.log(f/20)/L),j0=Math.floor(j),fr=j-j0;a[k]=(b[j0]*(1-fr)+b[j0+1]*fr)/255*140-140;}},
 getFloatTimeDomainData(a){const w=KD.data[key+'W'];if(!w){a.fill(0);return;}const n=a.length,m=w.length;
  for(let i=0;i<n;i++){const x=i*(m-1)/Math.max(1,n-1),i0=Math.floor(x),fr=x-i0;a[i]=(w[i0]*(1-fr)+w[Math.min(m-1,i0+1)]*fr)/16384;}}};}
function kdBq(type,f,Q,gain){const sr=KD.sr,nyq=sr/2;f=Math.min(Math.max(f,0),nyq);const w0=2*Math.PI*f/sr,cw=Math.cos(w0),sw=Math.sin(w0),A=10**(gain/40);
 let b0=1,b1=0,b2=0,a0=1,a1=0,a2=0;const aQ=sw/(2*Math.max(Q,1e-4)),aDb=sw/(2*10**(Q/20));
 if(type==='lowpass'){b0=(1-cw)/2;b1=1-cw;b2=b0;a0=1+aDb;a1=-2*cw;a2=1-aDb;}
 else if(type==='highpass'){b0=(1+cw)/2;b1=-(1+cw);b2=b0;a0=1+aDb;a1=-2*cw;a2=1-aDb;}
 else if(type==='bandpass'){b0=aQ;b2=-aQ;a0=1+aQ;a1=-2*cw;a2=1-aQ;}
 else if(type==='notch'){b0=1;b1=-2*cw;b2=1;a0=1+aQ;a1=-2*cw;a2=1-aQ;}
 else if(type==='allpass'){b0=1-aQ;b1=-2*cw;b2=1+aQ;a0=1+aQ;a1=-2*cw;a2=1-aQ;}
 else if(type==='peaking'){b0=1+aQ*A;b1=-2*cw;b2=1-aQ*A;a0=1+aQ/A;a1=-2*cw;a2=1-aQ/A;}
 else if(type==='highshelf'){const al=sw/2*Math.SQRT2,sA=2*Math.sqrt(A)*al;b0=A*((A+1)+(A-1)*cw+sA);b1=-2*A*((A-1)+(A+1)*cw);b2=A*((A+1)+(A-1)*cw-sA);a0=(A+1)-(A-1)*cw+sA;a1=2*((A-1)-(A+1)*cw);a2=(A+1)-(A-1)*cw-sA;}
 return{getFrequencyResponse(F,mag,ph){for(let i=0;i<F.length;i++){const w=2*Math.PI*F[i]/sr,c1=Math.cos(w),s1=Math.sin(w),c2=Math.cos(2*w),s2=Math.sin(2*w);
  const nr=b0+b1*c1+b2*c2,ni=-(b1*s1+b2*s2),dr=a0+a1*c1+a2*c2,di=-(a1*s1+a2*s2);mag[i]=Math.sqrt((nr*nr+ni*ni)/(dr*dr+di*di));if(ph)ph[i]=Math.atan2(ni,nr)-Math.atan2(di,dr);}}};}
function kdFakeMod(s){
 if(s.type==='filter'){const T=[['lowpass','allpass'],['lowpass','lowpass'],['highpass','highpass'],['bandpass','allpass'],['notch','allpass'],['peaking','allpass']],ty=cur(s,'type'),t=T[ty]||T[1],
   fr=Math.min(20*1000**cur(s,'cut'),KD.sr*.45),res=cur(s,'res'),q=ty<=2?res*24:ty===5?.7+res*6:.5+res*res*20;
   return{f1:kdBq(t[0],fr,q,ty===5?6+res*18:0),f2:kdBq(t[1],fr,t[1]==='allpass'?.5:-3,0)};}
 if(s.type==='formant'){const fm=formantAt(cur(s,'voice'),cur(s,'vowel'),cur(s,'shift')),sh=cur(s,'sharp');
   return{pre:kdBq('highshelf',1200,1,6),bands:fm.map(([f,bw,a],j)=>({f:kdBq('bandpass',Math.min(f,KD.sr*.45),f/bw*sh,0),g:{gain:{value:a*(1+j*.3)}}}))};}
 return undefined;}
function kdCtrl(){slots.forEach(s=>{if(MODS[s.type].ctrl){const o=KD.ctrl[s.i];if(o)CVAL[s.uid]=o.slice(0,MODS[s.type].outs.length);}s.mod=kdFakeMod(s);s.modR=undefined;});}
function kdSettings(){if(!KD.ready)return;kdEmit({t:'settings',settings:{limit:MASTER.limit,mono:MASTER.mono,quality:S.quality??1,srcLevel:SRC.level,srcMonitor:SRC.monitor,uiScale:+$('#uisz').value}});}
function kdPushMacros(){S.macros.forEach((m,i)=>{if(!m.auto)kdEmit({t:'macro',i,v:m.v});});}
function kdAfterLoad(){
 if(SRC.type==='demo'||SRC.type==='file'){SRC.type='sidechain';srcUI();}
 if(KD.ready&&!KD.initLoading){kdPushMacros();S.macros.forEach((m,i)=>{KD.held[i]=performance.now()+400;});}}
if(KD.on){
 document.title='Kaleidrome';
 S.an=kdAnalyser('m',4096);S.srcAn=kdAnalyser('src',2048);slots.forEach(s=>{s.an=kdAnalyser('s'+s.i,2048);});
 // the on-screen keyboard and wheels play the plugin; host MIDI comes back here for display only
 const midiLocal=midiEvent;
 midiEvent=function(type,ch,a,b,fromHost){if(!fromHost)kdEmit({t:'midi',type,ch,a,b:b||0});midiLocal(type,ch,a,b);};
 // macro knobs → host parameters (with gestures, so DAW automation records cleanly)
 macEls.forEach((e,i)=>{
  e.knob.addEventListener('pointerdown',()=>{KD.drag[i]=true;kdEmit({t:'gesture',i,on:true});kdEmit({t:'macro',i,v:S.macros[i].v});});
  e.knob.addEventListener('pointermove',ev=>{if(KD.drag[i]&&e.knob.hasPointerCapture(ev.pointerId))kdEmit({t:'macro',i,v:S.macros[i].v});});
  const up=()=>{if(KD.drag[i]){KD.drag[i]=false;KD.held[i]=performance.now()+300;kdEmit({t:'macro',i,v:S.macros[i].v});kdEmit({t:'gesture',i,on:false});}};
  e.knob.addEventListener('pointerup',up);e.knob.addEventListener('lostpointercapture',up);
  const once=()=>{KD.held[i]=performance.now()+300;kdEmit({t:'gesture',i,on:true});kdEmit({t:'macro',i,v:S.macros[i].v});kdEmit({t:'gesture',i,on:false});};
  e.knob.addEventListener('dblclick',once);e.knob.addEventListener('keydown',ev=>{if(/^(Arrow|Page)/.test(ev.key))once();});
 });
 ['#limit','#mono','#srcmon'].forEach(q=>$(q).addEventListener('click',kdSettings));
 ['#qual','#uisz'].forEach(q=>$(q).addEventListener('change',kdSettings));
 $('#srclvl').addEventListener('change',kdSettings);
 // state: send a snapshot whenever the patch changes (the plugin ignores identical ones)
 setInterval(()=>{if(!KD.ready)return;const j=JSON.stringify(snapshot('state'));if(j!==KD.last){KD.last=j;kdEmit({t:'state',json:j});}},60);
 window.__JUCE__.backend.addEventListener('kd',c=>{if(c.type==='chunk')kdUnchunk(c,kdOnMsg);else kdOnMsg(c);});
 function kdOnMsg(d){
  if(d.type==='init'){
   KD.sr=d.sr||48000;const st=d.settings||{};
   MASTER.limit=st.limit!==false;$('#limit').setAttribute('aria-pressed',MASTER.limit);
   MASTER.mono=!!st.mono;$('#mono').setAttribute('aria-pressed',MASTER.mono);
   S.quality=st.quality??1;$('#qual').value=S.quality;
   SRC.level=st.srcLevel??1;SRC.monitor=!!st.srcMonitor;
   if(st.uiScale)setUI(+st.uiScale);
   KD.initLoading=true;
   try{const snap=JSON.parse(d.snapshot);restoring=true;try{loadPreset(snap);}finally{restoring=false;}
    (d.macros||[]).forEach((v,i)=>{if(!S.macros[i].auto)S.macros[i].v=v;KD.macros[i]=v;});updMacroUI();}catch(e){console.error(e);}
   KD.initLoading=false;srcUI();
   KD.last=JSON.stringify(snapshot('state'));KD.ready=true;
   HIST.stack=[];HIST.idx=-1;
   setStatus('Kaleidrome '+(d.version||'')+' — tempo and transport follow your DAW');
   return;}
  if(d.type!=='frame')return;
  KD.beat0=d.beat;KD.beatAt=performance.now();KD.bpm=d.bpm;KD.playing=!!d.playing;KD.lat=d.lat;KD.sr=d.sr;
  KD.macros=d.macros;KD.ctrl=d.ctrl;KD.vowel=d.vowel;KD.meter=d.meter;
  S.playing=KD.playing;if(Math.abs(S.bpm-d.bpm)>.001){S.bpm=d.bpm;$('#bpm').value=+d.bpm.toFixed(2);}
  KD.data.mS=kdB64(d.spec);KD.data.srcS=kdB64(d.srcSpec);KD.data.srcW=new Int16Array(kdB64(d.srcWave).buffer);
  for(let i=0;i<8;i++){if(d.slotSpec[i]){KD.data['s'+i+'S']=kdB64(d.slotSpec[i]);KD.data['s'+i+'W']=new Int16Array(kdB64(d.slotWave[i]).buffer);}}
  (d.midi||[]).forEach(([ty,ch,a,b,f])=>{const T=['on','off','cc','bend','at'][ty];midiEvent(T,ch,ty>=3?f:a,b,true);});
  kdEmit({t:'ack'});
 }
 kdEmit({t:'ready'});
}
'''
R('requestAnimationFrame(tick);\n}\n</script>', 'requestAnimationFrame(tick);\n' + BRIDGE + '}\n</script>')

# ---------------------------------------------------------------- split into small files
# Every file the editor loads is kept under 32 KB: JUCE's Linux web view passes resources through a pipe that
# corrupts messages larger than its buffer. The script is stored as JSON string parts and run as one script
# by indirect eval, so its block scope is untouched.
import json
UI = ROOT / 'Resources' / 'ui'
for old in UI.glob('app-*.js'):
    old.unlink()
scripts = re.findall(r'<script>(.*?)</script>', h, re.S)
assert len(scripts) == 1
code = scripts[0]
PART = 24000
parts = [code[i:i + PART] for i in range(0, len(code), PART)]
tags = []
for n, chunk in enumerate(parts):
    (UI / f'app-{n}.js').write_text(('window.__kdParts=window.__kdParts||[];' if n == 0 else '') + f'__kdParts.push({json.dumps(chunk)});\n', encoding='utf-8')
    tags.append(f'<script src="app-{n}.js"></script>')
tags.append('<script>(0,eval)(window.__kdParts.join(""));</script>')
h = h.replace(f'<script>{code}</script>', '\n'.join(tags))
out = UI / 'index.html'
out.write_text(h, encoding='utf-8')
sizes = [out.stat().st_size] + [(UI / f'app-{n}.js').stat().st_size for n in range(len(parts))]
assert max(sizes) < 32 * 1024, sizes
print(f'wrote {out.relative_to(ROOT)} + {len(parts)} script parts (largest file {max(sizes)//1024} KB)')
