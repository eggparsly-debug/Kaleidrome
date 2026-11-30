// Null-tests C++ modules against the original prototype worklets (prototype/fx-worklet.js).
// usage: node tools/null_test.js <path-to-KaleidromeTests>
// Each case runs the JS processor in node and the C++ module through the test harness on the same input,
// then reports the residual (difference) level relative to the output level.
const fs = require('fs'), os = require('os'), path = require('path'), { execFileSync } = require('child_process');
const exe = process.argv[2];
const SR = 48000, B = 128, SECS = 3, N = SR * SECS;
let procs = {};
global.sampleRate = SR; global.currentTime = 0;
global.AudioWorkletProcessor = class { constructor() { this.port = { postMessage() {}, onmessage: null }; } };
global.registerProcessor = (n, c) => procs[n] = c;
eval(fs.readFileSync(path.join(__dirname, '../prototype/fx-worklet.js'), 'utf8'));
// formantAt() from the prototype, for the spectral-vocal engine
const html = fs.readFileSync(path.join(__dirname, '../prototype/index.html'), 'utf8');
eval(html.match(/const FORM = \{[\s\S]*?\n\};/)[0].replace('const FORM', 'global.FORM'));
const VPATH = 'uoaei', clamp = (v, a, b) => Math.max(a, Math.min(b, v));
function formantAt(vt, pos, shift) { const tab = FORM[['Bass', 'Tenor', 'Alto', 'Soprano'][vt] || 'Tenor'], v = clamp(pos, 0, 4), i0 = Math.min(3, Math.floor(v)), fr = v - i0, A = tab[VPATH[i0]], B2 = tab[VPATH[i0 + 1]], sh = 2 ** ((shift || 0) / 12);
  return [0, 1, 2, 3, 4].map(j => [Math.exp(Math.log(A[0][j]) * (1 - fr) + Math.log(B2[0][j]) * fr) * sh, A[2][j] * (1 - fr) + B2[2][j] * fr, 10 ** ((A[1][j] * (1 - fr) + B2[1][j] * fr) / 20)]); }

// deterministic input: chord + pluck + noise bursts; source: different chord
let seed = 1; const rnd = () => { seed = (seed * 16807) % 2147483647; return seed / 2147483647; };
const input = new Float32Array(N), source = new Float32Array(N);
for (let i = 0; i < N; i++) {
  const t = i / SR, b = t * 2, env = Math.exp(-(b % 1) * 4);
  input[i] = .2 * Math.sin(2 * Math.PI * 147 * t) + .12 * Math.sin(2 * Math.PI * 220.5 * t) * env + .1 * Math.sign(Math.sin(2 * Math.PI * 293 * t)) * env + (b % 2 < .05 ? (rnd() * 2 - 1) * .3 : 0);
  source[i] = .25 * Math.sin(2 * Math.PI * 98 * t + 2 * Math.sin(2 * Math.PI * 196 * t)) + .1 * Math.sin(2 * Math.PI * 392.7 * t);
}
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'kdnull-'));
fs.writeFileSync(path.join(tmp, 'in.f32'), Buffer.from(input.buffer));
fs.writeFileSync(path.join(tmp, 'src.f32'), Buffer.from(source.buffer));

function runJs(name, msgs, opts, withSrc) {
  global.currentTime = 0;
  const P = new procs[name]({ processorOptions: opts || {} });
  for (const m of msgs) P.port.onmessage({ data: m });
  const out = new Float32Array(N * 2);
  for (let off = 0; off + B <= N; off += B) {
    const x = input.subarray(off, off + B), s = source.subarray(off, off + B);
    const o = [new Float32Array(B), new Float32Array(B)];
    P.process(withSrc ? [[x, x], [s, s]] : [[x, x]], [o]);
    for (let i = 0; i < B; i++) { out[(off + i) * 2] = o[0][i]; out[(off + i) * 2 + 1] = o[1][i]; }
    global.currentTime = (off + B) / SR; // exact, like the plugin's sample clock
  }
  return out;
}
function runCpp(type, params, withSrc, fftN) {
  if (fftN) params = Object.assign({ _fft: fftN }, params);
  const o = path.join(tmp, 'out.f32');
  execFileSync(exe, ['module', type, JSON.stringify(params), path.join(tmp, 'in.f32'), o].concat(withSrc ? [path.join(tmp, 'src.f32')] : []));
  const b = fs.readFileSync(o); return new Float32Array(b.buffer, b.byteOffset, b.length / 4);
}
const DIVS = [.125, 1 / 6, .25, 1 / 3, .5, .75, 1, 1.5, 2, 4], rateHz = v => .01 * 1000 ** v;
const notes = [0, 300, 700, 1000, 1200, 700].map((c, i) => ({ s: i, c, l: i === 3 ? 2 : 1 }));
const cases = [
  ['spectral pitch+delay+sieve', 'kd-spectral', [{ p: { pitch: 7, dmix: .5, fb: .6, tilt: .5, shAmt: .3, sieve: .5, blur: .3, dbeats: .75, shInt: 12 } }], { N: 2048 }, 'spectral', { pitch: 7, dmix: .5, fb: .6, tilt: .5, shAmt: .3, sieve: .5, blur: .3, dtime: 5, shInt: 0 }],
  ['spectral shift+snap', 'kd-spectral', [{ p: { pitch: 5.3, snap: 1, shift: 120 } }], { N: 1024 }, 'spectral', { pitch: 5.3, snap: 1, shift: 120 }, false, 1024],
  ['beat repeat', 'kd-repeat', [{ p: { on: 1, div: .25, drift: -2, decay: .9, gate: .7 }, bpm: 120, t0: 0 }], null, 'repeat', { on: 1, div: 2, drift: -2, decay: .9, gate: .7 }],
  ['split 4 copies detuned', 'kd-split', [{ p: { copies: 4, detune: 20, offset: 22, depth: .4, div: .6, spread: .85 } }], null, 'split', { copies: 4, detune: 20 }],
  ['flanger classic', 'kd-flange', [{ p: { mode: 0, rate: rateHz(.4), sync: 0, shape: 0, center: .8, depth: 3, fb: .55, damp: .3, drive: .2, stereo: .25 }, bpm: 120, t0: 0 }], null, 'flanger', { mode: 0, drive: .2 }],
  ['flanger barberpole synced', 'kd-flange', [{ p: { mode: 2, rate: rateHz(.4), sync: 3, shape: 0, center: .8, depth: 3, fb: -.6, damp: .3, drive: 0, stereo: .25 }, bpm: 120, t0: 0 }], null, 'flanger', { mode: 2, sync: 3, fb: -.6 }],
  ['phaser 8 stages', 'kd-phaser', [{ p: { mode: 0, stages: 8, rate: rateHz(.4), sync: 0, shape: 1, center: .45, range: 3, spread: .5, fb: .4, stereo: .25 }, bpm: 120, t0: 0 }], null, 'phaser', { stages: 3, shape: 1, spread: .5 }],
  ['phaser barberpole', 'kd-phaser', [{ p: { mode: 1, stages: 12, rate: rateHz(.3), sync: 0, shape: 0, center: .45, range: 3, spread: 0, fb: .4, stereo: .25 }, bpm: 120, t0: 0 }], null, 'phaser', { mode: 1, stages: 4, rate: .3 }],
  ['comb chord', 'kd-comb', [{ p: { mode: 3, pc: 300, root: 293.66, fb: .85, damp: .25, spread: 8, sweep: 2, rate: rateHz(.4), sync: 0, shape: 0, drive: .2, stereo: .25 }, chord: [0, 300, 700], bpm: 120, t0: 0 }], null, 'comb', { mode: 3, sweep: 2, _tune: { pc: 300, chord: [0, 300, 700], root: 293.66 } }],
  ['comb notches', 'kd-comb', [{ p: { mode: 1, pc: -200, root: 293.66, fb: .7, damp: .25, spread: 8, sweep: 0, rate: rateHz(.4), sync: 0, shape: 0, drive: .2, stereo: .25 }, chord: [0, 300, 700], bpm: 120, t0: 0 }], null, 'comb', { mode: 1, fb: .7, _tune: { pc: -200, chord: [0, 300, 700], root: 293.66 } }],
  ['glitch shuffle', 'kd-glitch', [{ p: { mode: 1, on: 1, len: 4, div: .25, chance: .7, rev: .3, time: 1, seed: 3 }, bpm: 120, t0: 0 }], null, 'glitch', { mode: 1, on: 1, len: 2, div: 2, rev: .3, seed: 3 }],
  ['glitch tape stop', 'kd-glitch', [{ p: { mode: 2, on: 1, len: 4, div: .25, chance: .7, rev: .2, time: 1, seed: 1 }, bpm: 120, t0: 0 }], null, 'glitch', { mode: 2, on: 1 }],
  ['glitch lookback', 'kd-glitch', [{ p: { mode: 0, on: 1, len: 2, div: .25, chance: .7, rev: .2, time: 1, seed: 1 }, bpm: 120, t0: 0 }], null, 'glitch', { mode: 0, on: 1, len: 1 }],
  ['step gate', 'kd-gate', [{ p: { depth: .9, smooth: .2, div: .25 }, steps: [1, .2, .7, 0, 1, .5], bpm: 120, t0: 0 }], null, 'seq', { depth: .9, smooth: .2, _steps: [1, .2, .7, 0, 1, .5] }],
  ['resonator bank', 'kd-reso', [{ p: { drive: .4 }, res: [[293.66, .5, 1.5], [587.3, .3, 1], [440, .4, 2], [1250.2, .2, .4]] }], null, 'reso', { drive: .4, _res: [[293.66, .5, 1.5], [587.3, .3, 1], [440, .4, 2], [1250.2, .2, .4]] }],
  ['ring mod', 'kd-xmod', [{ p: { mode: 0, amt: .8, gain: 1.5, tone: .8 } }], { kind: 'ring' }, 'ring', { mode: 0, amt: .8, gain: 1.5, tone: .8 }, true],
  ['cross FM both ways', 'kd-xmod', [{ p: { mode: 2, amt: 1, gain: 1, tone: 1, depth: .4, fb: .3 } }], { kind: 'fm' }, 'xfm', { mode: 2, depth: .4, fb: .3 }, true],
  ['reshape source curve', 'kd-xmod', [{ p: { mode: 0, amt: 1, gain: 1, tone: 1, drive: .5 } }], { kind: 'shape' }, 'reshape', { mode: 0, drive: .5 }, true],
  ['reshape envelope swap', 'kd-xmod', [{ p: { mode: 1, amt: .9, gain: 1, tone: .7, drive: .3 } }], { kind: 'shape' }, 'reshape', { mode: 1, amt: .9, tone: .7, drive: .3 }, true],
  ['morph', 'kd-morph', [{ p: { mode: 0, morph: .6, width: .3, gain: 1 } }], { N: 2048 }, 'morph', { mode: 0, morph: .6 }, true],
  ['vocode source→main', 'kd-morph', [{ p: { mode: 1, morph: .8, width: .3, gain: 1.2 } }], { N: 2048 }, 'morph', { mode: 1, morph: .8, gain: 1.2 }, true],
  ['spectral gate', 'kd-morph', [{ p: { mode: 4, morph: 1, width: .3, gain: 1 } }], { N: 2048 }, 'morph', { mode: 4, morph: 1 }, true],
  ['arp spectral shift', 'kd-arp', [{ p: { mode: 1, poly: 0, div: .25, gate: .75, glide: .2, trans: 0, width: 35, snap: 1, L: 6, root: 293.66 }, notes, bpm: 120, t0: 0 }], null, 'arp', { mode: 1, _notes: notes, _root: 293.66, _L: 6 }],
  ['arp granular mono', 'kd-arp', [{ p: { mode: 0, poly: 1, div: .25, gate: .75, glide: .2, trans: 1200, width: 35, snap: 1, L: 6, root: 293.66 }, notes, bpm: 120, t0: 0 }], null, 'arp', { mode: 0, poly: 1, trans: 12, _notes: notes, _root: 293.66, _L: 6 }],
  ['arp formant-keeping', 'kd-arp', [{ p: { mode: 2, poly: 0, div: .5, gate: .9, glide: .2, trans: 0, width: 35, snap: 1, L: 6, root: 293.66 }, notes, bpm: 120, t0: 0 }], null, 'arp', { mode: 2, rate: 4, gate: .9, _notes: notes, _root: 293.66, _L: 6 }],
  ['arp scale sieve', 'kd-arp', [{ p: { mode: 3, poly: 0, div: .25, gate: .75, glide: .2, trans: 0, width: 50, snap: 1, L: 6, root: 293.66 }, notes, bpm: 120, t0: 0 }], null, 'arp', { mode: 3, width: 50, _notes: notes, _root: 293.66, _L: 6 }],
  ['arp harmonic sieve', 'kd-arp', [{ p: { mode: 4, poly: 0, div: .25, gate: .75, glide: .2, trans: 0, width: 35, snap: 1, L: 6, root: 293.66 }, notes, bpm: 120, t0: 0 }], null, 'arp', { mode: 4, _notes: notes, _root: 293.66, _L: 6 }],
  ['arp harmonic snap', 'kd-arp', [{ p: { mode: 5, poly: 0, div: .25, gate: .75, glide: .2, trans: 0, width: 35, snap: .6, L: 6, root: 293.66 }, notes, bpm: 120, t0: 0 }], null, 'arp', { mode: 5, hsnap: .6, _notes: notes, _root: 293.66, _L: 6 }],
  ['formant: spectral vocal', 'kd-vocal', [{ p: { mode: 1, vowel: 1.3, shift: 2, sharp: 1.4 }, form: formantAt(2, 1.3, 2) }], null, 'formant', { engine: 1, vowel: 1.3, voice: 2, shift: 2, sharp: 1.4, gain: 1 }],
  ['formant: vocal tract', 'kd-vocal', [{ p: { mode: 2, vowel: 3.2, shift: -3, sharp: 1 } }], null, 'formant', { engine: 2, vowel: 3.2, shift: -3, gain: 1 }],
];
const rmsOf = (a, from) => { let s = 0, n = 0; for (let i = from; i < a.length; i++) { s += a[i] * a[i]; n++; } return Math.sqrt(s / n); };
let worst = -999, fails = 0;
console.log('case'.padEnd(30), 'out dB'.padStart(8), 'resid dB'.padStart(9), 'null'.padStart(8));
for (const c of cases) {
  const [label, proc, msgs, opts, type, params, withSrc, fftN] = c;
  const js = runJs(proc, msgs, opts, withSrc);
  const cp = runCpp(type, params, withSrc, fftN);
  // compare after a 0.5 s settle (parameter smoothers start from different points)
  const from = SR * .5 * 2; let s = 0, n = 0;
  for (let i = from; i < js.length; i++) { const d = js[i] - cp[i]; s += d * d; n++; }
  const o = rmsOf(js, from), r = Math.sqrt(s / n), nul = 20 * Math.log10((r + 1e-12) / (o + 1e-12));
  // phase-vocoder pitch engines pick a winner among bins of near-equal magnitude; on broadband bursts float rounding
  // can pick differently (inaudible), so those cases get a looser bound
  const loose = /arp (spectral|formant|harmonic snap)/.test(label);
  worst = Math.max(worst, nul); const bad = nul > (loose ? -25 : -40);
  if (bad) fails++;
  console.log(label.padEnd(30), (20 * Math.log10(o + 1e-12)).toFixed(1).padStart(8), (20 * Math.log10(r + 1e-12)).toFixed(1).padStart(9), nul.toFixed(1).padStart(8), bad ? '  <-- check' : '');
}
// voicebox: random phases make a sample null impossible; compare levels instead
{
  const ev = [{ t: .5, c: 's' }, { t: .8, c: 'p' }, { t: 1.1, c: 'm' }, { t: 1.4, c: 'h' }, { t: 1.7, c: 'k' }, { t: 2.0, c: 'sh' }, { t: 2.3, c: 't' }];
  const form = formantAt(1, 2, 0);
  const js = runJs('kd-voice', [{ p: { breath: .5, cons: .9, clen: 1, duck: 1, tex: .5, trig: 0, tsens: .5 }, form, ev }], null);
  const cp = runCpp('voice', { breath: .5, cons: .9, _form: form, _ev: ev.map(e => ({ ...e, ncl: false })) });
  const a = 20 * Math.log10(rmsOf(js, 0)), b = 20 * Math.log10(rmsOf(cp, 0));
  console.log('voicebox (level only)'.padEnd(30), a.toFixed(1).padStart(8), b.toFixed(1).padStart(9), (b - a).toFixed(2).padStart(8), Math.abs(b - a) > 1 ? '  <-- check' : '');
  if (Math.abs(b - a) > 1) fails++;
}
console.log(`worst null ${worst.toFixed(1)} dB; ${fails} to check`);
fs.rmSync(tmp, { recursive: true });
process.exit(fails ? 1 : 0);
