// Kaleidrome prototype — AudioWorklet DSP: spectral rack + tempo-synced beat repeat
const TAU = Math.PI * 2;
// one-pole coefficients from time constants, so behaviour is identical at 44.1, 48, 96 kHz…
const kms = ms => 1 - Math.exp(-1000 / (sampleRate * ms));
const rel = ms => Math.exp(-1000 / (sampleRate * ms));
const wrap = x => x - TAU * Math.round(x / TAU);

class FFT {
  constructor(n) {
    this.n = n;
    const bits = Math.log2(n);
    this.rev = new Uint32Array(n);
    for (let i = 0; i < n; i++) {
      let r = 0;
      for (let b = 0; b < bits; b++) r |= ((i >> b) & 1) << (bits - 1 - b);
      this.rev[i] = r;
    }
    this.cos = new Float32Array(n / 2);
    this.sin = new Float32Array(n / 2);
    for (let i = 0; i < n / 2; i++) {
      this.cos[i] = Math.cos(TAU * i / n);
      this.sin[i] = -Math.sin(TAU * i / n);
    }
  }
  transform(re, im, inv) {
    const n = this.n, rev = this.rev;
    for (let i = 0; i < n; i++) {
      const j = rev[i];
      if (j > i) {
        let t = re[i]; re[i] = re[j]; re[j] = t;
        t = im[i]; im[i] = im[j]; im[j] = t;
      }
    }
    for (let size = 2; size <= n; size <<= 1) {
      const half = size >> 1, step = n / size;
      for (let i = 0; i < n; i += size) {
        for (let j = 0, k = 0; j < half; j++, k += step) {
          const c = this.cos[k], s = inv ? -this.sin[k] : this.sin[k];
          const a = i + j, b = a + half;
          const tr = re[b] * c - im[b] * s, ti = re[b] * s + im[b] * c;
          re[b] = re[a] - tr; im[b] = im[a] - ti;
          re[a] += tr; im[a] += ti;
        }
      }
    }
    if (inv) for (let i = 0; i < n; i++) { re[i] /= n; im[i] /= n; }
  }
}

class SpectralProc extends AudioWorkletProcessor {
  constructor(opts) {
    super();
    const N = this.N = (opts && opts.processorOptions && opts.processorOptions.N) || 2048, H = this.H = N / 4, K = this.K = N / 2 + 1, F = this.F = Math.round(200 * 512 / H);
    this.fft = new FFT(N);
    this.win = new Float32Array(N);
    for (let i = 0; i < N; i++) this.win[i] = 0.5 - 0.5 * Math.cos(TAU * i / N);
    this.re = new Float32Array(N); this.im = new Float32Array(N);
    this.tM = new Float32Array(K); this.tF = new Float32Array(K);
    this.fbM = new Float32Array(K); this.fbF = new Float32Array(K);
    this.p = { freeze: 0, blur: 0, pitch: 0, snap: 0, shift: 0, sieve: 0, width: 25,
      dbeats: 0.75, dmix: 0, fb: 0.6, tilt: 0.5, shInt: 12, shAmt: 0 };
    this.scale = { cents: [0, 200, 300, 500, 700, 900, 1000], period: 1200, root: 62 };
    this.bpm = 120; this.dead = false;
    this.ch = [this.mk(), this.mk()];
    this.port.onmessage = e => {
      const d = e.data;
      if (d.p) Object.assign(this.p, d.p);
      if (d.scale) this.scale = d.scale;
      if (d.bpm) this.bpm = d.bpm;
      if (d.kill) this.dead = true;
    };
  }
  mk() {
    const { N, H, K, F } = this;
    return { inb: new Float32Array(N), acc: new Float32Array(N), ready: new Float32Array(H), hp: 0,
      lastPh: new Float32Array(K), sumPh: new Float32Array(K), mag: new Float32Array(K), frq: new Float32Array(K),
      zM: new Float32Array(K), zF: new Float32Array(K), bM: new Float32Array(K),
      oM: new Float32Array(K), oF: new Float32Array(K),
      dM: new Float32Array(F * K), dF: new Float32Array(F * K), dw: 0, env: 0 };
  }
  snapSemis(semis) {
    const { cents, period } = this.scale;
    const target = semis * 100;
    let best = 0, bd = 1e9;
    for (let o = -4; o <= 4; o++) for (const v of cents) {
      const c = o * period + v, d = Math.abs(c - target);
      if (d < bd) { bd = d; best = c; }
    }
    return best / 100;
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0];
    const N = this.N, H = this.H;
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null;
      const y = out[c], s = this.ch[c];
      for (let i = 0; i < y.length; i++) {
        s.inb[N - H + s.hp] = x ? x[i] : 0;
        y[i] = s.ready[s.hp];
        if (++s.hp === H) { s.hp = 0; this.frame(s); }
      }
    }
    return true;
  }
  frame(s) {
    const { N, H, K, F, re, im, win, p } = this;
    const sr = sampleRate, ex = TAU * H / N;
    for (let i = 0; i < N; i++) { re[i] = s.inb[i] * win[i]; im[i] = 0; }
    s.inb.copyWithin(0, H);
    this.fft.transform(re, im, false);

    const neutral = p.freeze < 0.01 && p.blur < 0.01 && Math.abs(p.pitch) < 0.01 && !(p.snap && Math.abs(p.pitch) >= 0.01)
      && Math.abs(p.shift) < 0.5 && p.sieve < 0.01 && p.dmix < 0.002;
    const mag = s.mag, frq = s.frq;
    let sumIn = 0;
    for (let k = 0; k < K; k++) {
      const r = re[k], q = im[k];
      const m = Math.sqrt(r * r + q * q), ph = Math.atan2(q, r);
      const d = wrap(ph - s.lastPh[k] - k * ex);
      s.lastPh[k] = ph;
      mag[k] = m; frq[k] = k + d / ex;
      if (neutral) s.sumPh[k] = ph;
    }
    const b = p.blur * 0.96;
    if (b > 0.001) for (let k = 0; k < K; k++) { s.bM[k] = s.bM[k] * b + mag[k] * (1 - b); mag[k] = s.bM[k]; }
    else s.bM.set(mag);
    const a = p.freeze;
    if (a < 0.5) { s.zM.set(mag); s.zF.set(frq); }

    if (neutral) {
      const wo = s.dw * K;
      s.dM.set(mag, wo); s.dF.set(frq, wo); s.dw = (s.dw + 1) % F;
      this.synthOut(s, true);
      return;
    }

    if (a > 0.001) for (let k = 0; k < K; k++) {
      mag[k] = mag[k] * (1 - a) + s.zM[k] * a;
      if (a >= 0.5) frq[k] = s.zF[k] + (Math.random() - 0.5) * 0.12;
    }

    if (p.sieve > 0.001) {
      const sc = this.scale, P = sc.period, cents = sc.cents, w = Math.max(1, p.width);
      const rootHz = 440 * Math.pow(2, (sc.root - 69) / 12);
      for (let k = 1; k < K; k++) {
        const f = Math.abs(frq[k]) * sr / N;
        if (f < 25) continue;
        let c = 1200 * Math.log2(f / rootHz);
        c = ((c % P) + P) % P;
        let dmin = 1e9;
        for (let j = 0; j < cents.length; j++) {
          let dd = Math.abs(c - cents[j]);
          if (dd > P / 2) dd = P - dd;
          if (dd < dmin) dmin = dd;
        }
        const g = Math.exp(-(dmin / w) * (dmin / w));
        mag[k] *= 1 - p.sieve * (1 - g);
      }
    }

    let semis = p.pitch;
    if (p.snap) semis = this.snapSemis(semis);
    const ratio = Math.pow(2, semis / 12), sb = p.shift * N / sr;
    const oM = s.oM, oF = s.oF;
    if (Math.abs(ratio - 1) > 1e-4 || Math.abs(sb) > 0.01) {
      oM.fill(0); oF.fill(0);
      const comp = ratio > 1 ? Math.sqrt(ratio) * 1.1 : 1;
      for (let k = 0; k < K; k++) {
        const nk = Math.round(k * ratio + sb);
        if (nk > 0 && nk < K) {
          if (mag[k] > oM[nk]) oF[nk] = frq[k] * ratio + sb;
          oM[nk] += mag[k] * comp;
        }
      }
    } else { oM.set(mag); oF.set(frq); }
    for (let k = 0; k < K; k++) sumIn += oM[k];

    // spectral delay with per-bin time tilt and shimmer in the feedback loop
    const base = Math.max(1, Math.min(F - 2, p.dbeats * 60 / this.bpm * sr / H));
    const dw = s.dw, fbM = this.fbM, fbF = this.fbF, tM = this.tM, tF = this.tF;
    fbM.fill(0); fbF.fill(0);
    const shR = Math.pow(2, p.shInt / 12), sa = p.shAmt;
    for (let k = 0; k < K; k++) {
      let dk = base * (1 + p.tilt * 0.9 * (2 * k / K - 1));
      dk = Math.max(1, Math.min(F - 1, Math.round(dk)));
      const ri = ((dw - dk + F) % F) * K + k;
      const dm = s.dM[ri], df = s.dF[ri];
      tM[k] = dm; tF[k] = df;
      if (sa < 1) { const v = dm * (1 - sa); if (v > fbM[k]) fbF[k] = df; fbM[k] += v; }
      if (sa > 0) {
        const nk = Math.round(k * shR);
        if (nk > 0 && nk < K) { const v = dm * sa; if (v > fbM[nk]) fbF[nk] = df * shR; fbM[nk] += v; }
      }
    }
    const fb = Math.min(0.97, p.fb), wo = dw * K;
    s.env = Math.max(sumIn, s.env * 0.993);
    let sumOut = 0;
    for (let k = 0; k < K; k++) {
      const a1 = oM[k], a2 = fb * fbM[k];
      s.dM[wo + k] = a1 + a2; s.dF[wo + k] = a1 >= a2 ? oF[k] : fbF[k];
      sumOut += a1 + a2;
    }
    const cap = 3 * s.env + 1e-9;
    if (sumOut > cap) { const g = cap / sumOut; for (let k = 0; k < K; k++) s.dM[wo + k] *= g; }
    s.dw = (dw + 1) % F;
    const dm = p.dmix;
    if (dm > 0.002) for (let k = 0; k < K; k++) {
      const v = tM[k] * dm;
      oM[k] *= 1 - dm * 0.5;
      if (v > oM[k]) oF[k] = tF[k];
      oM[k] += v;
    }
    this.synthOut(s, false);
  }
  synthOut(s, passthrough) {
    const { N, H, K, re, im, win } = this;
    if (!passthrough) {
      const ex = TAU * H / N;
      for (let k = 0; k < K; k++) {
        let ph = s.sumPh[k] + s.oF[k] * ex;
        ph = ph % TAU; s.sumPh[k] = ph;
        const m = s.oM[k];
        re[k] = Number.isFinite(m) ? m * Math.cos(ph) : 0;
        im[k] = Number.isFinite(m) ? m * Math.sin(ph) : 0;
      }
      im[0] = 0; im[N / 2] = 0;
      for (let k = 1; k < N / 2; k++) { re[N - k] = re[k]; im[N - k] = -im[k]; }
    }
    this.fft.transform(re, im, true);
    const acc = s.acc, g = 2 / 3;
    for (let i = 0; i < N; i++) acc[i] += re[i] * win[i] * g;
    for (let i = 0; i < H; i++) s.ready[i] = acc[i];
    acc.copyWithin(0, H); acc.fill(0, N - H);
  }
}

class RepeatProc extends AudioWorkletProcessor {
  constructor() {
    super();
    this.L = Math.floor(sampleRate * 8);
    this.buf = [new Float32Array(this.L), new Float32Array(this.L)];
    this.w = 0;
    this.p = { on: 0, div: 0.25, gate: 1, drift: 0, decay: 1 };
    this.bpm = 120; this.t0 = 0; this.dead = false;
    this.kMix = kms(5); this.rep = false; this.start = 0; this.slice = 1; this.ph = 0; this.idx = 0; this.lastCell = -1e9; this.mixG = 0;
    this.port.onmessage = e => {
      const d = e.data;
      if (d.p) Object.assign(this.p, d.p);
      if (d.bpm) this.bpm = d.bpm;
      if (d.t0 !== undefined) this.t0 = d.t0;
      if (d.kill) this.dead = true;
    };
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, sr = sampleRate, p = this.p;
    const spb = 60 / this.bpm, L = this.L;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    for (let i = 0; i < n; i++) {
      const beat = (currentTime + i / sr - this.t0) / spb;
      const cell = Math.floor(beat / p.div);
      const l = xL ? xL[i] : 0, r = xR ? xR[i] : 0;
      if (!(this.rep && this.idx > 0)) { this.buf[0][this.w] = l; this.buf[1][this.w] = r; }
      if (cell !== this.lastCell) {
        this.lastCell = cell;
        if (p.on > 0.5) {
          if (!this.rep) { this.rep = true; this.start = this.w; this.idx = 0; }
          else this.idx++;
          this.slice = Math.max(64, Math.round(p.div * spb * sr));
          this.ph = 0;
        } else this.rep = false;
      }
      this.mixG += ((this.rep ? 1 : 0) - this.mixG) * this.kMix;
      let wl = 0, wr = 0;
      if (this.mixG > 1e-4) {
        const rate = Math.pow(2, p.drift * this.idx / 12);
        const pos = (this.ph * rate) % this.slice;
        const gl = p.gate * this.slice;
        const env = pos < gl ? Math.min(1, pos / 48, (gl - pos) / 96) : 0;
        const g = Math.pow(p.decay, this.idx) * Math.max(0, env);
        const rp = this.start + pos, i0 = Math.floor(rp), fr = rp - i0;
        const a = ((i0 % L) + L) % L, b2 = (a + 1) % L;
        wl = (this.buf[0][a] * (1 - fr) + this.buf[0][b2] * fr) * g;
        wr = (this.buf[1][a] * (1 - fr) + this.buf[1][b2] * fr) * g;
      }
      this.ph++;
      out[0][i] = l * (1 - this.mixG) + wl * this.mixG;
      if (out[1]) out[1][i] = r * (1 - this.mixG) + wr * this.mixG;
      if (!(this.rep && this.idx > 0)) this.w = (this.w + 1) % L;
    }
    return true;
  }
}

registerProcessor('kd-spectral', SpectralProc);
registerProcessor('kd-repeat', RepeatProc);

// ---------- biquad helpers ----------
function hpC(f, q, sr) { const w = TAU * Math.min(f, sr * 0.45) / sr, cs = Math.cos(w), al = Math.sin(w) / (2 * q), a0 = 1 + al; return [(1 + cs) / 2 / a0, -(1 + cs) / a0, (1 + cs) / 2 / a0, -2 * cs / a0, (1 - al) / a0]; }
function lpC(f, q, sr) { const w = TAU * Math.min(f, sr * 0.45) / sr, cs = Math.cos(w), al = Math.sin(w) / (2 * q), a0 = 1 + al; return [(1 - cs) / 2 / a0, (1 - cs) / a0, (1 - cs) / 2 / a0, -2 * cs / a0, (1 - al) / a0]; }
function bpC(f, q, sr) { const w = TAU * Math.min(f, sr * 0.45) / sr, al = Math.sin(w) / (2 * q), a0 = 1 + al; return [al / a0, 0, -al / a0, -2 * Math.cos(w) / a0, (1 - al) / a0]; }
class Bq {
  constructor(c) { this.c = c; this.x1 = 0; this.x2 = 0; this.y1 = 0; this.y2 = 0; }
  run(x) { const c = this.c, y = c[0] * x + c[1] * this.x1 + c[2] * this.x2 - c[3] * this.y1 - c[4] * this.y2;
    this.x2 = this.x1; this.x1 = x; this.y2 = this.y1; this.y1 = y; return y; }
}

// ---------- voicebox: consonants carved out of the input (STFT) ----------
// Spectral shapes follow published consonant acoustics: /s/ noise from ~2 kHz up with peaks near 4.5 and 7.5 kHz;
// /sh/ 2–6.5 kHz peaking near 3.5–4 kHz; /f/ /th/ flat with slight high-frequency emphasis; bursts are diffuse-falling
// for labials (~600–800 Hz), diffuse-rising for alveolars (4 kHz+), compact near the vowel's F2 for velars;
// nasals have N1 ~250–300 Hz, little energy above ~3.5 kHz, and an antiformant (m ~1 kHz, n ~1.8 kHz, ng >3 kHz).
const TPL = {
  s: [[100, -50], [1500, -38], [2500, -24], [3800, -6], [4500, 0], [6000, -4], [7500, 0], [11000, -5], [20000, -18]],
  sh: [[100, -45], [1500, -28], [2200, -10], [3000, -2], [3800, 0], [4800, -3], [6500, -12], [10000, -26], [20000, -36]],
  f: [[100, -32], [600, -20], [2000, -11], [5000, -5], [8000, 0], [14000, -3], [20000, -12]],
  th: [[100, -32], [600, -22], [2000, -13], [5000, -6], [8000, -2], [13000, 0], [20000, -9]],
  pB: [[100, -14], [400, -3], [700, 0], [1500, -6], [3000, -12], [6000, -20], [20000, -30]],
  tB: [[100, -32], [500, -22], [1500, -13], [3000, -4], [4500, 0], [8000, 0], [16000, -6], [20000, -14]]
};
const CONS = {
  p: { cl: .06, b: 'pB', bd: .012, asp: .055, bl: 1 }, b: { cl: .045, b: 'pB', bd: .008, asp: .008, bl: .55, vb: 1 },
  t: { cl: .055, b: 'tB', bd: .014, asp: .06, bl: 1.1 }, d: { cl: .04, b: 'tB', bd: .009, asp: .01, bl: .6, vb: 1 },
  k: { cl: .06, b: 'kB', bd: .02, asp: .065, bl: 1 }, g: { cl: .045, b: 'kB', bd: .012, asp: .012, bl: .6, vb: 1 },
  s: { fr: 's', fd: .13, fl: 1 }, z: { fr: 's', fd: .11, fl: .55, vo: 1 }, sh: { fr: 'sh', fd: .14, fl: .95 },
  ch: { cl: .045, b: 'tB', bd: .006, bl: .6, fr: 'sh', fd: .09, fl: 1 }, j: { cl: .035, b: 'tB', bd: .005, bl: .4, fr: 'sh', fd: .07, fl: .55, vo: 1, vb: 1 },
  f: { fr: 'f', fd: .12, fl: .4 }, v: { fr: 'f', fd: .09, fl: .3, vo: 1 }, th: { fr: 'th', fd: .1, fl: .35 },
  h: { hd: .11 }, m: { na: 1000, nd: .09 }, n: { na: 1800, nd: .08 }, ng: { na: 3200, nd: .1 },
  l: { lq: 'l', ld: .07 }, r: { lq: 'r', ld: .09 }, w: { lq: 'w', ld: .07 }, y: { lq: 'y', ld: .06 }
};
const lin = db => Math.pow(10, db / 20);
function tplAt(t, f) {
  if (f <= t[0][0]) return t[0][1];
  for (let i = 1; i < t.length; i++) if (f <= t[i][0]) {
    const a = t[i - 1], b = t[i], u = Math.log(f / a[0]) / Math.log(b[0] / a[0]);
    return a[1] + (b[1] - a[1]) * u;
  }
  return t[t.length - 1][1];
}
const bump = (f, c, oct) => { const d = Math.log2(Math.max(f, 1) / c) / oct; return Math.exp(-d * d); };
function nasalDB(f, anti) { // murmur: strong N1, weakened formants, antiformant, little energy above ~3.5 kHz
  let db = -4 + 5 * bump(f, 270, .5) - (f > 450 ? 9 : 0) - (f > 3500 ? 18 : 0) - 26 * bump(f, anti, .22);
  return db;
}
function liqDB(f, q) {
  if (q === 'l') return -15 * bump(f, 2500, .18) + 3 * bump(f, 1500, .3);
  if (q === 'r') return -16 * bump(f, 2800, .22) + 6 * bump(f, 1600, .25);
  if (q === 'w') return f > 1100 ? -12 : 2 * bump(f, 400, .5);
  return 6 * bump(f, 2300, .3) - 7 * bump(f, 900, .4); // y
}

class VoiceProc extends AudioWorkletProcessor {
  constructor() {
    super();
    const N = this.N = 512, H = this.H = 128, K = this.K = N / 2 + 1, sr = sampleRate;
    this.fft = new FFT(N);
    this.win = new Float32Array(N); for (let i = 0; i < N; i++) this.win[i] = 0.5 - 0.5 * Math.cos(TAU * i / N);
    this.re = new Float32Array(N); this.im = new Float32Array(N);
    this.fq = new Float32Array(K); for (let k = 0; k < K; k++) this.fq[k] = k * sr / N;
    this.tpl = {}; for (const key in TPL) this.tpl[key] = Float32Array.from(this.fq, f => lin(tplAt(TPL[key], f)));
    this.nas = {}; for (const a of [1000, 1800, 3200]) this.nas[a] = Float32Array.from(this.fq, f => lin(nasalDB(f, a)));
    this.liq = {}; for (const q of 'lrwy') this.liq[q] = Float32Array.from(this.fq, f => lin(liqDB(f, q)));
    this.formEnv = new Float32Array(K).fill(1); this.kB = new Float32Array(K);
    this.setForm([[650, 80, 1], [1080, 90, .5], [2650, 120, .45], [2900, 130, .4], [3250, 140, .08]]);
    this.p = { breath: .2, cons: .8, clen: 1, duck: .8, tex: .5, trig: 0, tsens: .5 };
    this.of = 0; this.os = 0; this.olast = -1; this.kOf = kms(1); this.kOs = kms(60);
    this.rph = new Float32Array(K); this.frameNo = [0, 0];
    this.D = new Float32Array(K); this.C = new Float32Array(K);
    this.ch = [0, 1].map(() => ({ inb: new Float32Array(N), acc: new Float32Array(N), ready: new Float32Array(H), hp: 0,
      held: new Float32Array(K), sm: new Float32Array(K), sb: new Float32Array(K), mag: new Float32Array(K) }));
    this.kA = kms(1); this.kR = rel(300); this.voices = []; this.pv = []; this.lvl = 0; this.vbLP = [0, 0]; this.vbA = 1 - Math.exp(-TAU * 250 / sr); this.lat = N / sr; this.dead = false;
    this.port.onmessage = e => {
      const d = e.data;
      if (d.p) Object.assign(this.p, d.p);
      if (d.form) this.setForm(d.form);
      if (d.ev) for (const ev of d.ev) { const df = CONS[ev.c]; if (!df) continue; this.voices.push({ t: ev.t, def: df }); if (df.cl) this.pv.push(this.mkPV(ev.t, df, ev.ncl)); }
      if (d.kill) this.dead = true;
    };
  }
  setForm(form) {
    this.form = form;
    const K = this.K, fq = this.fq; let mx = 1e-9;
    for (let k = 0; k < K; k++) {
      let v = .05;
      for (const [f, bw, a] of form) { const x = (fq[k] - f) / Math.max(40, bw); v += a / (1 + x * x); }
      this.formEnv[k] = v; if (v > mx) mx = v;
    }
    for (let k = 0; k < K; k++) this.formEnv[k] = Math.sqrt(this.formEnv[k] / mx);
    const F2 = this.F2 = Math.min(3000, Math.max(1500, form[1][0])); // velar burst sits close to the vowel's F2
    for (let k = 0; k < K; k++) this.kB[k] = lin(-22 + 22 * bump(fq[k], F2, .28) + 6 * bump(fq[k], F2 * 2.3, .2) * .5);
  }
  // stops run in the time domain so the closure is truly silent and the burst is a sharp transient
  mkPV(t, d, ncl) {
    const sr = sampleRate, L = Math.max(.3, this.p.clen), v = { t, d, cl: ncl ? .004 : d.cl * L, bd: d.bd || 0, asp: (d.asp || 0) * L };
    if (d.b) {
      let f, q, g; const rnd = () => .85 + Math.random() * .3;
      if (d.b === 'pB') { f = 750; q = .8; g = 3.8; }        // labial: diffuse-falling, energy around 600–800 Hz
      else if (d.b === 'tB') { f = 4500; q = 1.1; g = 1.9; } // alveolar: diffuse-rising, 4 kHz and up
      else { f = this.F2 || 1800; q = 2.6; g = 3.6; }       // velar: compact peak near the vowel's F2
      f *= .92 + Math.random() * .16; g *= rnd();
      v.bb = new Bq(bpC(f, q, sr)); v.bb2 = d.b === 'tB' ? new Bq(bpC(7000, 1, sr)) : d.b === 'kB' ? new Bq(bpC(f * 2.2, 3, sr)) : null;
      v.bg = g * (d.bl || 1); v.tau = Math.max(.003, v.bd * .45) * (.8 + Math.random() * .4); v.dbl = d.b === 'kB' ? .007 + Math.random() * .004 : 0;
      if (d.b === 'pB') v.blp = [new Bq(lpC(1300, .7, sr)), new Bq(lpC(1300, .7, sr))];
      else if (d.b === 'kB') v.blp = [new Bq(lpC(Math.min(4200, f * 1.9), .7, sr))];
    }
    if (v.asp > .015 && !d.vb) { // aspiration: breath shaped by the coming vowel's formants
      v.ab = this.form.map(f => ({ bq: new Bq(bpC(f[0], Math.max(.7, f[0] / f[1] * .6), sr)), a: f[2] }));
      v.ahp = new Bq(hpC(900, .7, sr));
    }
    v.end = v.cl + v.bd + Math.max(v.asp, .02) + .03;
    return v;
  }
  stops(inp, out, n) {
    const sr = sampleRate, p = this.p, duck = p.duck, cons = p.cons, lat = this.lat, pv = this.pv;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    for (let i = 0; i < n; i++) {
      const xin = ((xL ? xL[i] : 0) + (xR ? xR[i] : 0)) * .5, a = Math.abs(xin);
      this.lvl = a > this.lvl ? this.lvl + (a - this.lvl) * this.kA : this.lvl * this.kR;
      let g = 1, vbar = 0, add = 0;
      if (pv.length) {
        const tout = currentTime + i / sr;
        for (let k = pv.length - 1; k >= 0; k--) {
          const v = pv[k], u = tout - lat - v.t;
          if (u > v.end) { pv.splice(k, 1); continue; }
          if (u < 0) continue;
          // noise carved from the input: its level plus sign-scrambled input grit
          const nz = (Math.random() * 2 - 1) * this.lvl * 1.1 + xin * (Math.random() < .5 ? -1 : 1) * .5;
          if (u < v.cl) {
            const e = Math.min(1, Math.sin(Math.PI / 2 * Math.min(1, u / .008)) ** 2, (v.cl - u) / .0015 + (v.bb ? 1 : 0));
            g = Math.min(g, 1 - duck * e); if (v.d.vb) vbar = Math.max(vbar, .35 * e);
          } else {
            const ub = u - v.cl;
            if (v.bb && ub < v.bd + .02) {
              // soft raised-cosine onset; velars get the small second burst real /k/ /g/ often have
              const att = ub < .0012 ? Math.sin(Math.PI / 2 * ub / .0012) ** 2 : 1;
              let env = att * Math.exp(-ub / v.tau);
              if (v.dbl && ub > v.dbl) { const u2 = ub - v.dbl; env += .45 * Math.min(1, u2 / .001) * Math.exp(-u2 / (v.tau * .8)); }
              let s = v.bb.run(nz) * v.bg; if (v.bb2) s += v.bb2.run(nz) * v.bg * .45;
              if (v.blp) for (const f of v.blp) s = f.run(s);
              add += s * env * cons;
            }
            if (ub < v.bd * .4) { g = Math.min(g, 1 - duck); if (v.d.vb) vbar = Math.max(vbar, .35); continue; }
            const ua = ub - v.bd * .4;
            if (v.ab) {
              const x2 = ua / v.asp, env = Math.min(1, ua / .006) * (x2 < .55 ? 1 : Math.max(0, (1 - x2) / .45));
              let s = 0; for (const f of v.ab) s += f.bq.run(nz) * f.a;
              add += (v.ahp.run(s) * .6 + s * .4) * env * 1.8 * cons;
              const on = Math.sin(Math.PI / 2 * Math.max(0, Math.min(1, (ua - (v.asp - .018)) / .018))) ** 2; // voicing held back until the aspiration ends
              g = Math.min(g, 1 - duck * (1 - on));
            } else g = Math.min(g, 1 - duck * (1 - Math.sin(Math.PI / 2 * Math.min(1, ua / .014)) ** 2));
          }
        }
      }
      for (let c = 0; c < out.length && c < 2; c++) {
        const yv = out[c][i];
        this.vbLP[c] += (yv - this.vbLP[c]) * this.vbA;
        out[c][i] = yv * g + this.vbLP[c] * vbar + add;
      }
    }
  }
  // per-frame gates for every active consonant at time t (seconds)
  gates(t) {
    const L = Math.max(.3, this.p.clen), K = this.K, fq = this.fq, D = this.D, C = this.C;
    D.fill(1); C.fill(0);
    let mute = 0, hiDuck = 0, h = 0, voiceBar = 0, any = false;
    for (let i = this.voices.length - 1; i >= 0; i--) {
      const v = this.voices[i], d = v.def, u = t - v.t;
      const cl = (d.cl || 0) * L, bd = d.bd || 0, asp = (d.asp || 0) * L, fd = (d.fd || 0) * L, hd = (d.hd || 0) * L, nd = (d.nd || 0) * L, ld = (d.ld || 0) * L;
      const end = Math.max(cl + bd + fd, hd, nd, ld) + .03;
      if (d.cl && !d.fr) { if (u > end) this.voices.splice(i, 1); continue; }
      if (u > end) { this.voices.splice(i, 1); continue; }
      if (u < -.005) continue;
      any = true;
      const ramp = (x, a, r, len) => Math.max(0, Math.min(1, x / a, (len - x) / r));
      if (d.fr && u >= cl + bd && u < cl + bd + fd) {
        const e = ramp(u - cl - bd, .012, .028, fd), tp = this.tpl[d.fr];
        for (let k = 0; k < K; k++) C[k] += tp[k] * d.fl * 1.6 * e;
        if (d.vo) hiDuck = Math.max(hiDuck, .8 * e); else mute = Math.max(mute, .85 * e);
      }
      if (d.hd && u < hd) { const e = ramp(u, .01, .03, hd); h = Math.max(h, e); mute = Math.max(mute, .7 * e); }
      if (d.na && u < nd) { const e = ramp(u, .012, .02, nd), tb = this.nas[d.na]; for (let k = 0; k < K; k++) D[k] *= 1 + e * (tb[k] - 1); }
      if (d.lq && u < ld) { const e = ramp(u, .01, .03, ld), tb = this.liq[d.lq]; for (let k = 0; k < K; k++) D[k] *= 1 + e * (tb[k] - 1); }
    }
    const m = mute * this.p.duck;
    for (let k = 0; k < K; k++) {
      let g = D[k] * (1 - m);
      if (hiDuck && fq[k] > 600) g *= 1 - hiDuck;
      if (voiceBar && fq[k] < 320) g = Math.max(g, .3);
      D[k] = g;
    }
    this.hAmt = h; return any;
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], N = this.N, H = this.H;
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null, y = out[c], s = this.ch[c];
      for (let i = 0; i < y.length; i++) {
        s.inb[N - H + s.hp] = x ? x[i] : 0;
        y[i] = s.ready[s.hp];
        if (++s.hp === H) { s.hp = 0; this.frame(s, c, currentTime + (i + 1) / sampleRate); }
      }
    }
    this.stops(inp, out, out[0].length);
    if (this.p.trig === 1) { // transient detector: fast vs slow energy, posts onset times to the page
      const xL = inp && inp.length ? inp[0] : null, thr = 1.4 + (1 - this.p.tsens) * 3;
      if (xL) for (let i = 0; i < xL.length; i++) {
        const a = xL[i] * xL[i]; this.of += (a - this.of) * this.kOf; this.os += (a - this.os) * this.kOs;
        const t = currentTime + i / sampleRate;
        if (this.of > this.os * thr && this.of > 1e-5 && t - this.olast > .09) { this.olast = t; this.port.postMessage({ onset: t }); }
      }
    }
    return true;
  }
  frame(s, c, tNow) {
    const { N, H, K, re, im, win, p, fq } = this;
    for (let i = 0; i < N; i++) { re[i] = s.inb[i] * win[i]; im[i] = 0; }
    s.inb.copyWithin(0, H);
    this.fft.transform(re, im, false);
    // shared random phases so both ears get the same consonant
    if (c === 0) { for (let k = 0; k < K; k++) this.rph[k] = Math.random() * TAU; this.frameNo[0]++; }
    const any = c === 0 ? (this.anyNow = this.gates(tNow - N / 2 / sampleRate)) : this.anyNow;
    const mag = s.mag, rel = Math.exp(-H / (sampleRate * .3));
    for (let k = 0; k < K; k++) { mag[k] = Math.hypot(re[k], im[k]); s.held[k] = Math.max(mag[k], s.held[k] * rel); }
    // smooth across bins: sm keeps formants (±3 bins), sb keeps only the broad tilt (±8 bins)
    let lv = 0;
    for (let k = 0; k < K; k++) {
      let a = 0, b = 0, na = 0, nb = 0;
      for (let j = -8; j <= 8; j++) { const q = k + j; if (q < 1 || q >= K) continue; const v = s.held[q]; b += v; nb++; if (j >= -3 && j <= 3) { a += mag[q]; na++; } }
      s.sm[k] = a / na; s.sb[k] = b / nb; lv += s.sb[k];
    }
    lv /= K;
    const br = p.breath, cons = p.cons;
    if (!any && br < .001) { this.synth(s, true); return; }
    const D = this.D, C = this.C, tex = p.tex, hA = (this.hAmt || 0) * 1.4, rph = this.rph, fe = this.formEnv;
    for (let k = 0; k < K; k++) {
      const src = lv * (1 - tex) + s.sb[k] * tex;
      const noise = any ? src * C[k] * cons : 0;
      const wh = (s.sm[k] * br * .9 + (any ? s.held[k] * .5 * hA * cons : 0)) * (.35 + .65 * fe[k]);
      const nm = noise + wh, g = any ? D[k] : 1;
      re[k] = re[k] * g + nm * Math.cos(rph[k]);
      im[k] = im[k] * g + nm * Math.sin(rph[k]);
    }
    im[0] = 0; im[N / 2] = 0;
    for (let k = 1; k < N / 2; k++) { re[N - k] = re[k]; im[N - k] = -im[k]; }
    this.synth(s, false);
  }
  synth(s) {
    const { N, H, re, im, win } = this;
    this.fft.transform(re, im, true);
    const acc = s.acc;
    for (let i = 0; i < N; i++) acc[i] += re[i] * win[i] * (2 / 3);
    for (let i = 0; i < H; i++) s.ready[i] = acc[i];
    acc.copyWithin(0, H); acc.fill(0, N - H);
  }
}

// ---------- arpeggiator: drawn notes, six pitch engines ----------
// engines: 0 granular pitch shift, 1 spectral shift, 2 formant-keeping shift, 3 scale sieve, 4 harmonic sieve, 5 harmonic snap
class ArpProc extends AudioWorkletProcessor {
  constructor() {
    super();
    const sr = sampleRate, N = this.N = 1024, H = this.H = 256, K = this.K = N / 2 + 1;
    this.fft = new FFT(N); this.win = new Float32Array(N); for (let i = 0; i < N; i++) this.win[i] = .5 - .5 * Math.cos(TAU * i / N);
    this.re = new Float32Array(N); this.im = new Float32Array(N); this.env2 = new Float32Array(K); this.ps = new Float64Array(K + 1);
    this.p = { mode: 1, poly: 0, div: .25, gate: .7, glide: 0, trans: 0, width: 35, snap: 1, L: 8, root: 293.66 };
    this.notes = [{ s: 0, c: 0, l: 1 }]; this.act = []; this.env = new Float32Array(64); this.fenv = new Float32Array(64);
    this.W = Math.floor(sr * .045); this.GL = 1 << 15; this.gb = [new Float32Array(this.GL), new Float32Array(this.GL)]; this.gw = 0; this.gph = new Float32Array(65);
    this.od = [new Float32Array(N), new Float32Array(N)]; this.odw = 0;
    this.mono = { c: 0, e: 0, fe: 0, id: -1 };
    this.ch = [0, 1].map(() => ({ inb: new Float32Array(N), acc: new Float32Array(N), ready: new Float32Array(H), hp: 0,
      lastPh: new Float32Array(K), sumPh: new Float32Array(K), mag: new Float32Array(K), frq: new Float32Array(K), oM: new Float32Array(K), oF: new Float32Array(K) }));
    this.bpm = 120; this.t0 = 0; this.dead = false;
    this.port.onmessage = e => {
      const d = e.data;
      if (d.p) Object.assign(this.p, d.p);
      if (d.notes) this.notes = d.notes.slice(0, 64);
      if (d.bpm) this.bpm = d.bpm;
      if (d.t0 !== undefined) this.t0 = d.t0;
      if (d.kill) this.dead = true;
    };
  }
  // which notes sound at time t: [id, cents, on, rel] … (rel = steps since that note started)
  active(t) {
    const p = this.p, pos = (t - this.t0) / (60 / this.bpm) / p.div, L = Math.max(1, p.L | 0), st = Math.floor(pos), fr = pos - st, sm = ((st % L) + L) % L, a = this.act;
    a.length = 0;
    for (let i = 0; i < this.notes.length; i++) {
      const n = this.notes[i]; if (n.s >= L) continue;
      const rel = ((sm - n.s) % L + L) % L;
      if (rel < n.l) a.push(i, n.c, rel + fr < n.l - 1 + p.gate ? 1 : 0, rel + fr);
    }
    return a;
  }
  // voices for this moment: poly = every note with an envelope; mono = one gliding voice
  voices(a, ea, er, fe, glideK) {
    const V = [], p = this.p;
    if (p.poly) {
      let best = -1, br = 1e9; for (let j = 0; j < a.length; j += 4) if (a[j + 3] < br) { br = a[j + 3]; best = j; }
      const m = this.mono, on = best >= 0 ? a[best + 2] : 0;
      if (best >= 0) { if (m.e < .001) m.c = a[best + 1]; m.c += (a[best + 1] - m.c) * glideK; }
      if (fe) m.fe += (on - m.fe) * (on > m.fe ? ea : er); else m.e += (on - m.e) * (on > m.e ? ea : er);
      const e = fe ? m.fe : m.e; if (e > .0005) V.push(64, m.c, e);
      return V;
    }
    const env = fe ? this.fenv : this.env;
    for (let id = 0; id < 64; id++) {
      let on = 0, c = 0, found = false;
      for (let j = 0; j < a.length; j += 4) if (a[j] === id) { on = a[j + 2]; c = a[j + 1]; found = true; break; }
      if (!found && env[id] < .0005) { env[id] = 0; continue; }
      env[id] += (on - env[id]) * (on > env[id] ? ea : er);
      if (env[id] > .0005) V.push(id, found ? c : (this.notes[id] ? this.notes[id].c : 0), env[id]);
    }
    return V;
  }
  rd(b, d) { const L = this.GL, r = this.gw - d, i = Math.floor(r), f = r - i, a = ((i % L) + L) % L; return b[a] * (1 - f) + b[(a + 1) % L] * f; }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, sr = sampleRate, p = this.p, N = this.N, H = this.H;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    if ((p.mode | 0) === 0) { // granular, delayed by N so every engine has the same latency
      const W = this.W, glideK = p.glide > .001 ? 1 - Math.exp(-1 / (sr * (.002 + p.glide * .2))) : 1;
      let V = [];
      for (let i = 0; i < n; i++) {
        if ((i & 31) === 0) V = this.voices(this.active(currentTime + i / sr), .02 * 32 > 1 ? 1 : .6, .12, false, Math.min(1, glideK * 32));
        this.gb[0][this.gw] = xL ? xL[i] : 0; this.gb[1][this.gw] = xR ? xR[i] : 0;
        let l = 0, r = 0; const nv = V.length / 3, norm = 1 / (1 + .35 * Math.max(0, nv - 1));
        for (let j = 0; j < V.length; j += 3) {
          const id = V[j], ratio = Math.pow(2, (V[j + 1] + p.trans) / 1200), e = V[j + 2];
          let ph = this.gph[id] + (1 - ratio) / W; ph -= Math.floor(ph); this.gph[id] = ph;
          const p2 = (ph + .5) % 1, g1 = Math.sin(Math.PI * ph) ** 2, g2 = Math.sin(Math.PI * p2) ** 2, d1 = ph * W + 1, d2 = p2 * W + 1;
          l += (this.rd(this.gb[0], d1) * g1 + this.rd(this.gb[0], d2) * g2) * e;
          r += (this.rd(this.gb[1], d1) * g1 + this.rd(this.gb[1], d2) * g2) * e;
        }
        this.gw = (this.gw + 1) % this.GL;
        const w = this.odw; out[0][i] = this.od[0][w]; if (out[1]) out[1][i] = this.od[1][w];
        this.od[0][w] = l * norm * 1.7; this.od[1][w] = r * norm * 1.7; this.odw = (w + 1) % N;
      }
      return true;
    }
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = c ? xR : xL, y = out[c], s = this.ch[c];
      for (let i = 0; i < n; i++) {
        s.inb[N - H + s.hp] = x ? x[i] : 0; y[i] = s.ready[s.hp];
        if (++s.hp === H) { s.hp = 0; this.frame(s, c, currentTime + (i + 1) / sr - N / 2 / sr); }
      }
    }
    return true;
  }
  frame(s, c, t) {
    const { N, H, K, re, im, win, p } = this, sr = sampleRate, ex = TAU * H / N, binHz = sr / N, mode = p.mode | 0;
    for (let i = 0; i < N; i++) { re[i] = s.inb[i] * win[i]; im[i] = 0; }
    s.inb.copyWithin(0, H);
    this.fft.transform(re, im, false);
    if (c === 0) { const gk = p.glide > .001 ? 1 - Math.exp(-H / (sr * (.002 + p.glide * .2))) : 1; this.V = this.voices(this.active(t), .8, .25, true, gk); }
    const V = this.V, mag = s.mag, frq = s.frq;
    for (let k = 0; k < K; k++) {
      const m = Math.hypot(re[k], im[k]), ph = Math.atan2(im[k], re[k]);
      const d = wrap(ph - s.lastPh[k] - k * ex); s.lastPh[k] = ph; mag[k] = m; frq[k] = k + d / ex;
    }
    const oM = s.oM, oF = s.oF, nv = V.length / 3, norm = 1 / (1 + .35 * Math.max(0, nv - 1));
    if (mode === 3 || mode === 4) { // sieves: keep the input's own bins near the notes
      for (let k = 0; k < K; k++) {
        const f = Math.max(1, frq[k] * binHz); let w = 0;
        for (let j = 0; j < V.length; j += 3) {
          const f0 = p.root * Math.pow(2, (V[j + 1] + p.trans) / 1200);
          let dc;
          if (mode === 3) { const cc = 1200 * Math.log2(f / f0); dc = cc - 1200 * Math.round(cc / 1200); }
          else { const hn = Math.max(1, Math.round(f / f0)); dc = 1200 * Math.log2(f / (hn * f0)); }
          const g = Math.exp(-((dc / p.width) ** 2)) * V[j + 2]; if (g > w) w = g;
        }
        re[k] *= w; im[k] *= w;
      }
      for (let k = 1; k < N / 2; k++) { re[N - k] = re[k]; im[N - k] = -im[k]; }
      for (let k = 0; k < K; k++) s.sumPh[k] = Math.atan2(im[k], re[k]);
    } else {
      oM.fill(0); oF.fill(0);
      if (mode === 2) { const ps = this.ps, w = 6; ps[0] = 0; for (let k = 0; k < K; k++) ps[k + 1] = ps[k] + mag[k]; for (let k = 0; k < K; k++) { const a = Math.max(0, k - w), b = Math.min(K, k + w + 1); this.env2[k] = (ps[b] - ps[a]) / (b - a) + 1e-9; } }
      for (let j = 0; j < V.length; j += 3) {
        const cents = V[j + 1] + p.trans, e = V[j + 2] * norm;
        if (mode === 5) {
          const f0 = p.root * Math.pow(2, cents / 1200) / binHz, sn = p.snap;
          for (let k = 1; k < K; k++) { const f = frq[k], hn = Math.max(1, Math.round(f / f0)), nf = f + (hn * f0 - f) * sn, nk = Math.round(nf);
            if (nk > 0 && nk < K) { const m = mag[k] * e; if (m > oM[nk]) oF[nk] = nf; oM[nk] += m; } }
        } else {
          const r = Math.pow(2, cents / 1200), comp = r > 1 ? Math.sqrt(r) : 1;
          for (let k = 1; k < K; k++) { const nk = Math.round(k * r); if (nk <= 0 || nk >= K) continue;
            let m = mag[k] * e * comp; if (mode === 2) m = m / this.env2[k] * this.env2[nk];
            if (m > oM[nk]) oF[nk] = frq[k] * r; oM[nk] += m; }
        }
      }
      if (mode === 5 && V.length) { // snapping piles energy onto few bins: keep loudness equal to the input
        let ei = 0, eo = 0, ev = 0; for (let k = 0; k < K; k++) { ei += mag[k] * mag[k]; eo += oM[k] * oM[k]; }
        for (let j = 0; j < V.length; j += 3) ev = Math.max(ev, V[j + 2]);
        const g = eo > 1e-12 ? Math.sqrt(ei / eo) * ev : 0; for (let k = 0; k < K; k++) oM[k] *= g;
      }
      for (let k = 0; k < K; k++) {
        let ph = (s.sumPh[k] + oF[k] * ex) % TAU; s.sumPh[k] = ph;
        re[k] = oM[k] * Math.cos(ph); im[k] = oM[k] * Math.sin(ph);
      }
      im[0] = 0; im[N / 2] = 0;
      for (let k = 1; k < N / 2; k++) { re[N - k] = re[k]; im[N - k] = -im[k]; }
    }
    this.fft.transform(re, im, true);
    const acc = s.acc;
    for (let i = 0; i < N; i++) acc[i] += re[i] * win[i] * (2 / 3) * 1.7;
    for (let i = 0; i < H; i++) s.ready[i] = acc[i];
    acc.copyWithin(0, H); acc.fill(0, N - H);
  }
}

// ---------- step sequencer trance gate ----------
class GateProc extends AudioWorkletProcessor {
  constructor() {
    super();
    this.p = { depth: .8, smooth: .1, div: .25 }; this.steps = [1, .2, .7, .2]; this.g = 1;
    this.bpm = 120; this.t0 = 0; this.dead = false;
    this.port.onmessage = e => {
      const d = e.data;
      if (d.p) Object.assign(this.p, d.p);
      if (d.steps) this.steps = d.steps;
      if (d.bpm) this.bpm = d.bpm;
      if (d.t0 !== undefined) this.t0 = d.t0;
      if (d.kill) this.dead = true;
    };
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, sr = sampleRate, p = this.p, spb = 60 / this.bpm, S = this.steps;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    const c = Math.exp(-1 / (sr * (.001 + p.smooth * .06)));
    for (let i = 0; i < n; i++) {
      const st = Math.floor((currentTime + i / sr - this.t0) / spb / p.div), idx = ((st % S.length) + S.length) % S.length;
      this.g = this.g * c + S[idx] * (1 - c);
      const gain = 1 - p.depth * (1 - this.g);
      out[0][i] = (xL ? xL[i] : 0) * gain;
      if (out[1]) out[1][i] = (xR ? xR[i] : 0) * gain;
    }
    return true;
  }
}

registerProcessor('kd-voice', VoiceProc);
registerProcessor('kd-arp', ArpProc);
registerProcessor('kd-gate', GateProc);

// ---------- two-source effects: ring / AM, cross FM, reshape ----------
class XmodProc extends AudioWorkletProcessor {
  constructor(opts) {
    super();
    this.kind = (opts && opts.processorOptions && opts.processorOptions.kind) || 'ring';
    this.p = { mode: 0, amt: 1, gain: 1, tone: 1, depth: .3, fb: 0, drive: .5 };
    this.L = 8192; this.bm = [new Float32Array(this.L), new Float32Array(this.L)]; this.bs = [new Float32Array(this.L), new Float32Array(this.L)];
    this.w = [0, 0]; this.lp = [0, 0]; this.fo = [0, 0]; this.fs = [0, 0];
    this.W = 1024; this.cyc = [new Float32Array(1024), new Float32Array(1024)]; this.cw = [0, 0]; this.pk = [1e-3, 1e-3];
    this.ex = [0, 0]; this.es = [0, 0]; this.dead = false; this.kA = kms(2); this.kR = kms(35); this.sp = [0, 0]; this.kP = kms(80);
    this.sm = { amt: 1, gain: 1, depth: .3 }; this.kS = kms(20);
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.kill) this.dead = true; };
  }
  rd(b, w, d) { const L = this.L, r = w - d, i = Math.floor(r), f = r - i, a = ((i % L) + L) % L; return b[a] * (1 - f) + b[(a + 1) % L] * f; }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], sc = inputs[1], out = outputs[0], n = out[0].length, p = this.p, sr = sampleRate, kind = this.kind;
    const ta = 1 - Math.exp(-TAU * Math.min(20 * Math.pow(1000, p.tone), sr * .45) / sr), amt = p.amt, m = p.mode | 0;
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null, s = sc && sc.length ? sc[Math.min(c, sc.length - 1)] : null, y = out[c];
      const bm = this.bm[c], bs = this.bs[c], cyc = this.cyc[c], L = this.L, W = this.W;
      for (let i = 0; i < n; i++) {
        const xs = x ? x[i] : 0, sm = this.sm;
        if (c === 0) { sm.amt += (p.amt - sm.amt) * this.kS; sm.gain += (p.gain - sm.gain) * this.kS; sm.depth += (p.depth - sm.depth) * this.kS; }
        this.lp[c] += ((s ? s[i] * sm.gain : 0) - this.lp[c]) * ta;
        const ss = this.lp[c];
        this.sp[c] += (ss * ss - this.sp[c]) * this.kP;
        let r = 0;
        if (kind === 'ring') { // normalised by the source's own level so quiet sources still ring at full strength
          const n = 1 / (Math.sqrt(this.sp[c]) * 1.41 + .02), u = Math.max(-1, Math.min(1, ss * n));
          r = m === 0 ? xs * u * 1.3 : m === 1 ? xs * (.5 + .5 * u) * 1.25 : xs * Math.abs(u) * 1.8;
        } else if (kind === 'fm') {
          const w = this.w[c], maxD = sm.depth * .008 * sr + 2;
          bm[w] = xs + this.fo[c] * p.fb; bs[w] = ss + this.fs[c] * p.fb;
          const mS = Math.max(-1, Math.min(1, ss)), mX = Math.max(-1, Math.min(1, xs * 2));
          const a = this.rd(bm, w, maxD * (1 + mS) + 1), b = this.rd(bs, w, maxD * (1 + mX) + 1);
          this.fo[c] = a; this.fs[c] = b;
          r = m === 0 ? a : m === 1 ? b : (a + b) * .5;
          this.w[c] = (w + 1) % L;
        } else { // reshape
          if (m === 0) {
            const cw = this.cw[c]; cyc[cw] = ss; this.cw[c] = (cw + 1) % W;
            this.pk[c] = Math.max(Math.abs(ss), this.pk[c] * .9999);
            const u = (Math.max(-1, Math.min(1, xs * (1 + p.drive * 6))) * .5 + .5) * (W - 2), i0 = Math.floor(u), f = u - i0;
            const a = cyc[(this.cw[c] + i0) % W], b = cyc[(this.cw[c] + i0 + 1) % W];
            r = (a * (1 - f) + b * f) / (this.pk[c] + 1e-4) * .32;
          } else if (m === 1) {
            const ax = Math.abs(xs), as = Math.abs(ss);
            this.ex[c] += (ax - this.ex[c]) * (ax > this.ex[c] ? this.kA : this.kR);
            this.es[c] += (as - this.es[c]) * (as > this.es[c] ? this.kA : this.kR);
            r = xs * Math.min(8, this.es[c] / (this.ex[c] + 1e-4)) * (.6 + p.drive);
            r = Math.tanh(r);
          } else if (m === 2) r = Math.tanh(xs * (20 + p.drive * 200)) * Math.abs(ss) * 1.2;
          else r = Math.abs(xs) * (1 + p.drive) < Math.abs(ss) ? xs * (1 + p.drive) : ss;
        }
        y[i] = xs * (1 - sm.amt) + r * sm.amt;
      }
    }
    return true;
  }
}

// ---------- two-source spectral morph / vocode / gate ----------
class MorphProc extends AudioWorkletProcessor {
  constructor(opts) {
    super();
    const N = this.N = (opts && opts.processorOptions && opts.processorOptions.N) || 2048, H = this.H = N / 4, K = this.K = N / 2 + 1;
    this.fft = new FFT(N);
    this.win = new Float32Array(N); for (let i = 0; i < N; i++) this.win[i] = .5 - .5 * Math.cos(TAU * i / N);
    this.ra = new Float32Array(N); this.ia = new Float32Array(N); this.rs = new Float32Array(N); this.is = new Float32Array(N);
    this.ma = new Float32Array(K); this.ms = new Float32Array(K); this.ea = new Float32Array(K); this.es = new Float32Array(K); this.ps = new Float64Array(K + 1);
    this.p = { mode: 0, morph: .5, width: .3, gain: 1 };
    this.ch = [0, 1].map(() => ({ a: new Float32Array(N), s: new Float32Array(N), acc: new Float32Array(N), ready: new Float32Array(H), hp: 0 }));
    this.dead = false;
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.kill) this.dead = true; };
  }
  smooth(src, dst, w) {
    const K = this.K, ps = this.ps; ps[0] = 0;
    for (let k = 0; k < K; k++) ps[k + 1] = ps[k] + src[k];
    for (let k = 0; k < K; k++) { const a = Math.max(0, k - w), b = Math.min(K, k + w + 1); dst[k] = (ps[b] - ps[a]) / (b - a) + 1e-7; }
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], sc = inputs[1], out = outputs[0], N = this.N, H = this.H, g = this.p.gain;
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null, s = sc && sc.length ? sc[Math.min(c, sc.length - 1)] : null, y = out[c], st = this.ch[c];
      for (let i = 0; i < y.length; i++) {
        st.a[N - H + st.hp] = x ? x[i] : 0; st.s[N - H + st.hp] = s ? s[i] * g : 0;
        y[i] = st.ready[st.hp];
        if (++st.hp === H) { st.hp = 0; this.frame(st); }
      }
    }
    return true;
  }
  frame(st) {
    const { N, H, K, ra, ia, rs, is, win, ma, ms, ea, es, p } = this;
    for (let i = 0; i < N; i++) { ra[i] = st.a[i] * win[i]; ia[i] = 0; rs[i] = st.s[i] * win[i]; is[i] = 0; }
    st.a.copyWithin(0, H); st.s.copyWithin(0, H);
    this.fft.transform(ra, ia, false); this.fft.transform(rs, is, false);
    for (let k = 0; k < K; k++) { ma[k] = Math.hypot(ra[k], ia[k]); ms[k] = Math.hypot(rs[k], is[k]); }
    const m = p.morph, mode = p.mode | 0, w = 1 + Math.round(p.width * 40);
    if (mode === 1 || mode === 2 || mode === 4) { this.smooth(ma, ea, w); this.smooth(ms, es, w); }
    let meanS = 0; if (mode === 4) { for (let k = 0; k < K; k++) meanS += ms[k]; meanS = meanS / K + 1e-7; }
    for (let k = 0; k < K; k++) {
      const A = ma[k] + 1e-9, S = ms[k] + 1e-9;
      let rr, ri; // the processed bin, before blending with the main sound by `morph`
      if (mode === 0) { // magnitude morph, phase from whichever side dominates
        const mg = A * (1 - m) + S * m, useS = S * m > A * (1 - m);
        const cr = useS ? rs[k] / S : ra[k] / A, ci = useS ? is[k] / S : ia[k] / A;
        ra[k] = mg * cr; ia[k] = mg * ci; continue;
      } else if (mode === 1) { const mg = A / ea[k] * es[k]; rr = ra[k] / A * mg; ri = ia[k] / A * mg; }
      else if (mode === 2) { const mg = S / es[k] * ea[k]; rr = rs[k] / S * mg; ri = is[k] / S * mg; }
      else if (mode === 3) { if (S > A) { rr = rs[k]; ri = is[k]; } else { rr = ra[k]; ri = ia[k]; } }
      else if (mode === 4) { const q = S / meanS, gt = Math.min(1, q * q * .25); rr = ra[k] * gt; ri = ia[k] * gt; }
      else { rr = rs[k] / S * A; ri = is[k] / S * A; }
      ra[k] = ra[k] * (1 - m) + rr * m; ia[k] = ia[k] * (1 - m) + ri * m;
    }
    ia[0] = 0; ia[N / 2] = 0;
    for (let k = 1; k < N / 2; k++) { ra[N - k] = ra[k]; ia[N - k] = -ia[k]; }
    this.fft.transform(ra, ia, true);
    const acc = st.acc;
    for (let i = 0; i < N; i++) acc[i] += ra[i] * win[i] * (2 / 3);
    for (let i = 0; i < H; i++) st.ready[i] = acc[i];
    acc.copyWithin(0, H); acc.fill(0, N - H);
  }
}

registerProcessor('kd-xmod', XmodProc);
registerProcessor('kd-morph', MorphProc);

// ---------- LFO-driven modulation effects ----------
const SYNCB = [0, .25, .5, 1, 2, 4, 8, 16];
const hsh = n => { const x = Math.sin(n * 12.9898 + 78.233) * 43758.5453; return (x - Math.floor(x)) * 2 - 1; };
function lfoShape(shape, ph, env) { // ph is unwrapped phase in cycles; returns −1..1
  const f = ph - Math.floor(ph);
  switch (shape | 0) {
    case 0: return Math.sin(TAU * f);
    case 1: return 1 - 4 * Math.abs(f - .5);
    case 2: return 2 * f - 1;
    case 3: return 1 - 2 * f;
    case 4: { const n = Math.floor(ph), a = hsh(n), b = hsh(n + 1), u = (1 - Math.cos(Math.PI * f)) / 2; return a + (b - a) * u; }
    default: return Math.min(1, env * 6) * 2 - 1;
  }
}
class ModBase extends AudioWorkletProcessor {
  constructor() {
    super(); this.bpm = 120; this.t0 = 0; this.ph = 0; this.envF = 0; this.dead = false;
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.bpm) this.bpm = d.bpm; if (d.t0 !== undefined) this.t0 = d.t0; if (d.kill) this.dead = true; if (d.chord) this.chord = d.chord; };
  }
  basePhase(i) { // unwrapped LFO phase for sample i of this block
    const p = this.p;
    if (p.sync > 0) return (currentTime + i / sampleRate - this.t0) / (60 / this.bpm) / SYNCB[p.sync];
    this.ph += p.rate / sampleRate; return this.ph;
  }
  follow(x) { const a = Math.abs(x); if (!this.kA) { this.kA = kms(2); this.kR = kms(50); } this.envF += (a - this.envF) * (a > this.envF ? this.kA : this.kR); }
}
const dampK = d => 1 - Math.exp(-TAU * (500 + 18000 * (1 - d) * (1 - d)) / sampleRate);

class FlangerProc extends ModBase {
  constructor() {
    super();
    this.p = { mode: 0, rate: .25, sync: 0, shape: 0, center: 1, depth: 3, fb: .5, damp: .3, drive: 0, stereo: .25 };
    this.L = 8192; this.buf = [new Float32Array(this.L), new Float32Array(this.L)]; this.w = 0; this.lp = [0, 0];
    this.sm = { center: 1, depth: 3, fb: .5 }; this.kS = kms(25);
  }
  rd(b, ms) { const L = this.L, r = this.w - Math.max(.02, ms) * sampleRate / 1000, i = Math.floor(r), f = r - i, a = ((i % L) + L) % L; return b[a] * (1 - f) + b[(a + 1) % L] * f; }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, p = this.p, mode = p.mode | 0, dk = dampK(p.damp), dr = 1 + p.drive * 5;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    for (let i = 0; i < n; i++) {
      const ph0 = this.basePhase(i); this.follow(xL ? xL[i] : 0);
      const sm = this.sm; sm.center += (p.center - sm.center) * this.kS; sm.depth += (p.depth - sm.depth) * this.kS; sm.fb += (p.fb - sm.fb) * this.kS;
      const C = sm.center, Dp = sm.depth, FB = sm.fb;
      for (let c = 0; c < 2; c++) {
        const x = (c ? xR : xL) ? (c ? xR : xL)[i] : 0, b = this.buf[c], ph = ph0 + c * p.stereo * .5;
        let wet, dry = x;
        if (mode <= 1) {
          const l = lfoShape(p.shape, ph, this.envF);
          if (mode === 0) wet = this.rd(b, C + Dp * (l * .5 + .5));
          else { const fixed = C + Dp * .5; dry = this.rd(b, fixed); wet = this.rd(b, fixed + Dp * .5 * l); }
        } else { // barberpole: two staggered sweeps crossfaded so the notches keep moving one way
          wet = 0;
          for (let k = 0; k < 2; k++) {
            const s = (ph + k * .5) - Math.floor(ph + k * .5), w = Math.sin(Math.PI * s) ** 2;
            wet += this.rd(b, C + Dp * (mode === 2 ? 1 - s : s)) * w;
          }
        }
        this.lp[c] += (wet - this.lp[c]) * dk;
        b[this.w] = x + FB * Math.tanh(this.lp[c] * dr) / dr;
        if (out[c]) out[c][i] = .75 * (dry + wet) * (1 - Math.abs(FB) * .3);
      }
      this.w = (this.w + 1) % this.L;
    }
    return true;
  }
}

class PhaserProc extends ModBase {
  constructor() {
    super();
    this.p = { mode: 0, stages: 8, center: .45, range: 3, spread: 0, fb: .4, rate: .2, sync: 0, shape: 0, stereo: .25 };
    this.st = [0, 1].map(() => ({ x1: new Float32Array(48), y1: new Float32Array(48), a: new Float32Array(48), fb: 0 }));
    this.sm = { center: .45, range: 3, fb: .4 }; this.kS = kms(25);
  }
  coefs(st, pos, bank, n) {
    const p = this.p, sm = this.sm, sr = sampleRate, fc = 50 * Math.pow(160, sm.center);
    for (let i = 0; i < n; i++) {
      const f = Math.min(sr * .45, Math.max(20, fc * Math.pow(2, sm.range * .5 * pos + p.spread * (n > 1 ? i / (n - 1) - .5 : 0))));
      const t = Math.tan(Math.PI * f / sr); st.a[bank * 24 + i] = (t - 1) / (t + 1);
    }
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, p = this.p, mode = p.mode | 0, S = Math.min(24, Math.max(1, p.stages | 0));
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    const banks = mode === 0 ? 1 : 2;
    for (let i = 0; i < n; i++) {
      const ph0 = this.basePhase(i); this.follow(xL ? xL[i] : 0);
      const sm = this.sm; sm.center += (p.center - sm.center) * this.kS; sm.range += (p.range - sm.range) * this.kS; sm.fb += (p.fb - sm.fb) * this.kS;
      for (let c = 0; c < 2; c++) {
        const st = this.st[c], ph = ph0 + c * p.stereo * .5, x = (c ? xR : xL) ? (c ? xR : xL)[i] : 0;
        const wts = [1, 0];
        if ((i & 15) === 0) {
          if (mode === 0) this.coefs(st, lfoShape(p.shape, ph, this.envF), 0, S);
          else for (let b = 0; b < 2; b++) { const s = (ph + b * .5) - Math.floor(ph + b * .5); this.coefs(st, (mode === 1 ? s : 1 - s) * 2 - 1, b, S); }
        }
        if (mode) for (let b = 0; b < 2; b++) { const s = (ph + b * .5) - Math.floor(ph + b * .5); wts[b] = Math.sin(Math.PI * s) ** 2; }
        const vin = x + sm.fb * st.fb; let ap = 0;
        for (let b = 0; b < banks; b++) {
          let v = vin;
          for (let k = 0; k < S; k++) { const j = b * 24 + k, a = st.a[j], y = a * v + st.x1[j] - a * st.y1[j]; st.x1[j] = v; st.y1[j] = y; v = y; }
          ap += v * wts[b];
        }
        st.fb = Math.tanh(ap);
        if (out[c]) out[c][i] = .72 * (x + ap) * (1 - Math.abs(sm.fb) * .25);
      }
    }
    return true;
  }
}

class CombProc extends ModBase {
  constructor() {
    super();
    this.p = { mode: 0, pc: 0, root: 293.66, fb: .85, damp: .2, spread: 8, sweep: 0, rate: .2, sync: 0, shape: 0, drive: .2, stereo: .25 };
    this.chord = [0, 300, 700]; this.L = 8192;
    this.buf = [0, 1].map(() => [0, 1, 2].map(() => new Float32Array(this.L))); this.xb = [new Float32Array(this.L), new Float32Array(this.L)];
    this.lp = [0, 1].map(() => new Float32Array(3)); this.w = 0;
    this.sm = { pc: 0, fb: .85 }; this.kS = kms(30); this.dcx = [0, 0]; this.dcy = [0, 0]; this.dcR = 1 - TAU * 10 / sampleRate;
  }
  rd(b, d) { const L = this.L, r = this.w - d, i = Math.floor(r), f = r - i, a = ((i % L) + L) % L; return b[a] * (1 - f) + b[(a + 1) % L] * f; }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, p = this.p, sr = sampleRate, mode = p.mode | 0, dk = dampK(p.damp), dr = 1 + p.drive * 6;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    const nc = mode === 3 ? 3 : 1, sm = this.sm;
    for (let i = 0; i < n; i++) {
      const ph0 = this.basePhase(i); this.follow(xL ? xL[i] : 0);
      sm.pc += (p.pc - sm.pc) * this.kS; sm.fb += (p.fb - sm.fb) * this.kS;
      const g = mode === 2 ? -Math.abs(sm.fb) : sm.fb, norm = Math.sqrt(Math.max(.02, 1 - g * g));
      for (let c = 0; c < 2; c++) {
        const x = (c ? xR : xL) ? (c ? xR : xL)[i] : 0, ph = ph0 + c * p.stereo * .5, l = p.sweep ? lfoShape(p.shape, ph, this.envF) : 0;
        this.xb[c][this.w] = x;
        let y = 0;
        for (let k = 0; k < nc; k++) {
          const cents = sm.pc + (nc > 1 ? this.chord[k] : 0) + l * p.sweep * 100 + (c ? .5 : -.5) * p.spread;
          const d = Math.min(this.L - 4, Math.max(2, sr / (p.root * Math.pow(2, cents / 1200))));
          if (mode === 1) y += x + g * this.rd(this.xb[c], d);
          else { const b = this.buf[c][k], v = this.rd(b, d); this.lp[c][k] += (v - this.lp[c][k]) * dk; const yy = x + g * this.lp[c][k]; b[this.w] = yy; y += yy * norm; }
        }
        y /= nc;
        const yo = Math.tanh(y * dr * 1.9) / dr * (mode === 1 ? .6 : 1), dcy = yo - this.dcx[c] + this.dcR * this.dcy[c]; this.dcx[c] = yo; this.dcy[c] = dcy; // DC blocker
        if (out[c]) out[c][i] = dcy;
      }
      this.w = (this.w + 1) % this.L;
    }
    return true;
  }
}
registerProcessor('kd-flange', FlangerProc);
registerProcessor('kd-phaser', PhaserProc);
registerProcessor('kd-comb', CombProc);

// ---------- split: positioned copies with decorrelation and fixed detune ----------
const SPAN = [0, -.8, .8, -.42, .46, -.12], STF = [0, .55, .8, .3, 1, .15], SDF = [0, .5, .3, .9, .7, 1], SDT = [0, -1, 1, -.55, .6, -.25];
class SplitProc extends AudioWorkletProcessor {
  constructor() {
    super();
    this.p = { copies: 1, spread: .85, depth: .4, offset: 22, div: .6, detune: 0 };
    this.sm = { ...this.p }; this.k = kms(30);
    this.L = 1 << 15; this.buf = [new Float32Array(this.L), new Float32Array(this.L)]; this.w = 0; this.W = Math.floor(sampleRate * .04);
    this.ph = new Float32Array(6); this.lp = new Float32Array(6); this.x1 = new Float32Array(18); this.y1 = new Float32Array(18);
    this.apf = []; for (let i = 0; i < 6; i++) for (let j = 0; j < 3; j++) this.apf.push(180 * Math.pow(2, ((i * 7 + j * 3) % 10) / 10 * 6));
    this.dead = false;
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.kill) this.dead = true; };
  }
  rd(b, d) { const L = this.L, r = this.w - d, i = Math.floor(r), f = r - i, a = ((i % L) + L) % L; return b[a] * (1 - f) + b[(a + 1) % L] * f; }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, sr = sampleRate, p = this.p, sm = this.sm, W = this.W;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    for (let i = 0; i < n; i++) {
      for (const k in sm) sm[k] += (p[k] - sm[k]) * this.k;
      const l = xL ? xL[i] : 0, r = xR ? xR[i] : 0; this.buf[0][this.w] = l; this.buf[1][this.w] = r;
      const gains = [];
      let tot = 0; for (let c = 0; c < 6; c++) { const a = Math.max(0, Math.min(1, sm.copies - c)), g = a * (1 - SDF[c] * sm.depth * .55); gains.push(g); tot += g * g; }
      const norm = 1 / Math.sqrt(Math.max(tot, 1e-3));
      let oL = 0, oR = 0;
      for (let c = 0; c < 6; c++) {
        const g = gains[c] * norm; if (g < 1e-5 && c) continue;
        const dist = SDF[c] * sm.depth, d = (STF[c] * sm.offset / 1000 + dist * .006) * sr + 1;
        const cents = SDT[c] * sm.detune, ratio = Math.pow(2, cents / 1200);
        let vl, vr;
        if (Math.abs(cents) < .01) { vl = this.rd(this.buf[0], d); vr = this.rd(this.buf[1], d); }
        else {
          let ph = this.ph[c] + (1 - ratio) / W; ph -= Math.floor(ph); this.ph[c] = ph;
          const p2 = (ph + .5) % 1, g1 = Math.sin(Math.PI * ph) ** 2, g2 = 1 - g1;
          vl = this.rd(this.buf[0], d + ph * W) * g1 + this.rd(this.buf[0], d + p2 * W) * g2;
          vr = this.rd(this.buf[1], d + ph * W) * g1 + this.rd(this.buf[1], d + p2 * W) * g2;
        }
        if (c === 0) { oL += vl * g; oR += vr * g; continue; }
        let v = (vl + vr) * .5;
        for (let j = 0; j < 3; j++) { // decorrelating all-pass chain
          const q = c * 3 + j, t = Math.tan(Math.PI * Math.min(this.apf[q] * (.5 + sm.div), sr * .45) / sr), a = (t - 1) / (t + 1);
          const y = a * v + this.x1[q] - a * this.y1[q]; this.x1[q] = v; this.y1[q] = y; v = v * (1 - sm.div * .8) + y * sm.div * .8;
        }
        const fc = Math.min(20000 * Math.pow(.1, dist), sr * .45); this.lp[c] += (v - this.lp[c]) * (1 - Math.exp(-TAU * fc / sr)); v = this.lp[c];
        const pan = SPAN[c] * sm.spread, ang = (pan + 1) * Math.PI / 4;
        oL += v * Math.cos(ang) * g * 1.41; oR += v * Math.sin(ang) * g * 1.41;
      }
      out[0][i] = oL; if (out[1]) out[1][i] = oR;
      this.w = (this.w + 1) % this.L;
    }
    return true;
  }
}

// ---------- tempo glitch: lookback, slice shuffle, tape stop, reverse slices ----------
class GlitchProc extends AudioWorkletProcessor {
  constructor() {
    super();
    this.p = { mode: 0, on: 0, len: 4, div: .25, chance: .7, rev: .2, time: 1, seed: 1 };
    this.L = Math.floor(sampleRate * 20); this.buf = [new Float32Array(this.L), new Float32Array(this.L)]; this.w = 0;
    this.g = 0; this.k = kms(6); this.cell = -1e9; this.src = 0; this.revNow = false; this.cellStart = 0;
    this.rate = 1; this.rp = 0; this.stopping = false; this.bpm = 120; this.t0 = 0; this.dead = false;
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.bpm) this.bpm = d.bpm; if (d.t0 !== undefined) this.t0 = d.t0; if (d.kill) this.dead = true; };
  }
  rnd(n) { const x = Math.sin((n + this.p.seed * 1013) * 12.9898) * 43758.5453; return x - Math.floor(x); }
  rd(b, pos) { const L = this.L, i = Math.floor(pos), f = pos - i, a = ((i % L) + L) % L; return b[a] * (1 - f) + b[(a + 1) % L] * f; }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, sr = sampleRate, p = this.p, spb = 60 / this.bpm, mode = p.mode | 0;
    const xL = inp && inp.length ? inp[0] : null, xR = inp && inp.length ? inp[Math.min(1, inp.length - 1)] : null;
    const Ls = p.len * spb * sr, sl = Math.max(64, p.div * spb * sr);
    for (let i = 0; i < n; i++) {
      const l = xL ? xL[i] : 0, r = xR ? xR[i] : 0, on = p.on > .5;
      this.buf[0][this.w] = l; this.buf[1][this.w] = r;
      let wl = l, wr = r, tgt = on ? 1 : 0;
      if (mode === 0) { // replay exactly `len` beats ago
        const pos = this.w - Ls; wl = this.rd(this.buf[0], pos); wr = this.rd(this.buf[1], pos);
      } else if (mode === 1 || mode === 3) {
        const beat = (currentTime + i / sr - this.t0) / spb, cell = Math.floor(beat / p.div), ph = (beat / p.div - cell) * sl;
        if (cell !== this.cell) {
          this.cell = cell; this.cellStart = this.w;
          const nS = Math.max(1, Math.round(p.len / p.div)), roll = this.rnd(cell);
          if (mode === 1) { this.active = roll < p.chance; this.src = Math.floor(this.rnd(cell + .5) * nS); this.revNow = this.rnd(cell + .25) < p.rev; this.nS = nS; }
          else { this.active = roll < p.chance; this.revNow = true; }
        }
        if (this.active) {
          let pos;
          if (mode === 1) { const base = this.cellStart - Ls + this.src * sl; pos = this.revNow ? base + sl - ph : base + ph; }
          else pos = this.cellStart - ph; // previous slice, backwards
          const env = Math.min(1, ph / 96, (sl - ph) / 96);
          wl = this.rd(this.buf[0], pos) * env; wr = this.rd(this.buf[1], pos) * env;
        } else tgt = 0;
      } else { // tape stop: the read head slows to a halt; on release it spins back up and crossfades to live
        const T = Math.max(.05, p.time * spb);
        if (on && !this.stopping) { this.stopping = true; this.rp = this.w; this.rate = 1; }
        if (this.stopping) {
          this.rate = on ? Math.max(0, this.rate - 1 / (T * sr)) : Math.min(1, this.rate + 2 / (T * sr));
          this.rp += this.rate;
          wl = this.rd(this.buf[0], this.rp - 1); wr = this.rd(this.buf[1], this.rp - 1);
          tgt = on || this.rate < 1 ? 1 : 0;
          if (!on && this.rate >= 1 && this.g < .01) this.stopping = false;
        } else tgt = 0;
      }
      this.g += (tgt - this.g) * this.k;
      out[0][i] = l * (1 - this.g) + wl * this.g; if (out[1]) out[1][i] = r * (1 - this.g) + wr * this.g;
      this.w = (this.w + 1) % this.L;
    }
    return true;
  }
}

// ---------- tuned resonator bank ----------
class ResoProc extends AudioWorkletProcessor {
  constructor() {
    super();
    this.p = { drive: .3 }; this.R = []; this.st = [new Float32Array(96), new Float32Array(96)]; this.dead = false;
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.res) this.setRes(d.res); if (d.kill) this.dead = true; };
  }
  setRes(list) { // list of [freq, gain, t60]
    const sr = sampleRate;
    this.R = list.slice(0, 48).filter(r => r[0] > 20 && r[0] < sr * .45).map(([f, g, t]) => {
      const rr = Math.exp(-6.91 / (Math.max(.02, t) * sr)), w = TAU * f / sr;
      return { a1: -2 * rr * Math.cos(w), a2: rr * rr, b0: (1 - rr * rr) * .5 * g };
    });
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, R = this.R, dr = 1 + this.p.drive * 6;
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null, y = out[c], st = this.st[c];
      for (let i = 0; i < n; i++) {
        const xi = Math.tanh((x ? x[i] : 0) * dr) / Math.sqrt(dr); let s = 0;
        for (let k = 0; k < R.length; k++) { const q = R[k], y1 = st[k * 2], y2 = st[k * 2 + 1], v = q.b0 * xi - q.a1 * y1 - q.a2 * y2; st[k * 2 + 1] = y1; st[k * 2] = v; s += v; }
        y[i] = Math.tanh(s * 3) * .6;
      }
    }
    return true;
  }
}

// ---------- formant engines 1 & 2: spectral vocal (any sound speaks) and a vocal-tract tube ----------
const TRACT_V = { u: [20.5, 2.05, .45], o: [15.5, 2.35, .7], a: [13.5, 2.95, 1.1], e: [24, 2.6, 1.15], i: [27, 2.08, 1.1] };
class VocalProc extends AudioWorkletProcessor {
  constructor() {
    super();
    const N = this.N = 1024, H = this.H = 256, K = this.K = N / 2 + 1;
    this.fft = new FFT(N); this.win = new Float32Array(N); for (let i = 0; i < N; i++) this.win[i] = .5 - .5 * Math.cos(TAU * i / N);
    this.re = new Float32Array(N); this.im = new Float32Array(N); this.env = new Float32Array(K); this.ve = new Float32Array(K).fill(1); this.ps = new Float64Array(K + 1);
    this.p = { mode: 0, vowel: 2, shift: 0, sharp: 1 };
    this.ch = [0, 1].map(() => ({ inb: new Float32Array(N), acc: new Float32Array(N), ready: new Float32Array(H), hp: 0 }));
    // tract (Pink Trombone style Kelly–Lochbaum waveguide, two passes per sample)
    this.tn = 44; this.tr = [0, 1].map(() => ({ R: new Float32Array(64), L: new Float32Array(64), jR: new Float32Array(65), jL: new Float32Array(65), lp: 0, gi: 0, go: 0 }));
    this.dia = new Float32Array(64).fill(1.5); this.refl = new Float32Array(65); this.dl = new Float32Array(N); this.dw = 0;
    this.dead = false;
    this.port.onmessage = e => { const d = e.data; if (d.p) Object.assign(this.p, d.p); if (d.form) this.setForm(d.form); if (d.kill) this.dead = true; };
  }
  setForm(form) {
    const K = this.K, bin = sampleRate / this.N; let mx = 1e-9;
    for (let k = 0; k < K; k++) { const f = k * bin; let v = .0015; for (const [F, bw, a] of form) { const x = (f - F) / Math.max(30, bw); v += a / (1 + x * x); } v /= 1 + (f / 4000) ** 2; this.ve[k] = v; if (v > mx) mx = v; } // natural roll-off above the formants
    for (let k = 0; k < K; k++) this.ve[k] /= mx;
  }
  tract() { // diameters from the vowel position, tract length from formant shift
    const p = this.p, n = this.tn = Math.max(30, Math.min(60, Math.round(44 * Math.pow(2, -p.shift / 12)))), V = 'uoaei', v = Math.max(0, Math.min(4, p.vowel)), i0 = Math.min(3, Math.floor(v)), f = v - i0;
    const A = TRACT_V[V[i0]], B = TRACT_V[V[i0 + 1]], ti = A[0] + (B[0] - A[0]) * f, td = A[1] + (B[1] - A[1]) * f, lip = A[2] + (B[2] - A[2]) * f;
    const s = n / 44, blade = Math.round(10 * s), tip = Math.round(32 * s), lipS = Math.round(39 * s), tIdx = ti * s;
    for (let i = 0; i < n; i++) {
      let d = i < Math.round(7 * s) ? .6 : i < blade ? 1.1 : 1.5;
      if (i >= blade && i < lipS) { const t = 1.1 * Math.PI * (tIdx - i) / (tip - blade), ftd = 2 + (td - 2) / 1.5; let curve = (1.5 - ftd + 1.7) * Math.cos(t); if (i === blade - 2 || i === lipS - 1) curve *= .8; if (i === blade || i === lipS - 2) curve *= .94; d = 1.5 - curve; }
      if (i >= lipS) d = 1.5 * lip;
      d = Math.max(.05, d); this.dia[i] += (d - this.dia[i]) * .2;
    }
    for (let i = 1; i < n; i++) { const a = this.dia[i - 1] ** 2, b = this.dia[i] ** 2; this.refl[i] = (a - b) / (a + b + 1e-9); }
  }
  process(inputs, outputs) {
    if (this.dead) return false;
    const inp = inputs[0], out = outputs[0], n = out[0].length, mode = this.p.mode | 0, N = this.N, H = this.H;
    if (mode === 0) { for (const o of out) o.fill(0); return true; }
    if (mode === 2) {
      this.tract(); const tn = this.tn, refl = this.refl;
      for (let c = 0; c < out.length && c < 2; c++) {
        const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null, y = out[c], T = this.tr[c];
        for (let i = 0; i < n; i++) {
          const xi = x ? x[i] : 0; let o = 0;
          for (let pass = 0; pass < 2; pass++) {
            T.jR[0] = T.L[0] * .75 + xi * .5; T.jL[tn] = T.R[tn - 1] * -.85;
            for (let k = 1; k < tn; k++) { const w = refl[k] * (T.R[k - 1] + T.L[k]); T.jR[k] = T.R[k - 1] - w; T.jL[k] = T.L[k] + w; }
            for (let k = 0; k < tn; k++) { T.R[k] = T.jR[k] * .999; T.L[k] = T.jL[k + 1] * .999; }
            o += T.R[tn - 1] * .5;
          }
          T.gi += (xi * xi - T.gi) * .0002; T.go += (o * o - T.go) * .0002; // keep the tube's output level matched to the input
          const g = Math.min(8, Math.sqrt((T.gi + 1e-9) / (T.go + 1e-9)));
          const v = o * g; y[i] = v;
        }
      }
      // align with the spectral engine's latency
      for (let c = 0; c < out.length && c < 2; c++) { if (!this.tdl) this.tdl = [new Float32Array(N), new Float32Array(N)]; }
      for (let i = 0; i < n; i++) { const w = this.dw; for (let c = 0; c < out.length && c < 2; c++) { const v = out[c][i]; out[c][i] = this.tdl[c][w]; this.tdl[c][w] = v; } this.dw = (w + 1) % N; }
      return true;
    }
    for (let c = 0; c < out.length && c < 2; c++) {
      const x = inp && inp.length ? inp[Math.min(c, inp.length - 1)] : null, y = out[c], s = this.ch[c];
      for (let i = 0; i < n; i++) { s.inb[N - H + s.hp] = x ? x[i] : 0; y[i] = s.ready[s.hp]; if (++s.hp === H) { s.hp = 0; this.frame(s); } }
    }
    return true;
  }
  frame(s) { // whiten the input's own spectral envelope, then impose the vowel's
    const { N, H, K, re, im, win, env, ve, ps } = this, w = 8;
    for (let i = 0; i < N; i++) { re[i] = s.inb[i] * win[i]; im[i] = 0; }
    s.inb.copyWithin(0, H); this.fft.transform(re, im, false);
    ps[0] = 0; for (let k = 0; k < K; k++) ps[k + 1] = ps[k] + Math.hypot(re[k], im[k]);
    let ei = 0, eo = 0, mean = ps[K] / K + 1e-9;
    for (let k = 0; k < K; k++) { const a = Math.max(0, k - w), b = Math.min(K, k + w + 1); env[k] = Math.max((ps[b] - ps[a]) / (b - a), mean * .02); }
    for (let k = 0; k < K; k++) { const m2 = re[k] * re[k] + im[k] * im[k]; ei += m2; const g = ve[k] ** this.p.sharp / env[k]; re[k] *= g; im[k] *= g; eo += m2 * g * g; }
    const gn = Math.sqrt(ei / (eo + 1e-12)); for (let k = 0; k < K; k++) { re[k] *= gn; im[k] *= gn; }
    for (let k = 1; k < N / 2; k++) { re[N - k] = re[k]; im[N - k] = -im[k]; }
    this.fft.transform(re, im, true);
    const acc = s.acc; for (let i = 0; i < N; i++) acc[i] += re[i] * win[i] * (2 / 3);
    for (let i = 0; i < H; i++) s.ready[i] = acc[i]; acc.copyWithin(0, H); acc.fill(0, N - H);
  }
}
registerProcessor('kd-split', SplitProc);
registerProcessor('kd-glitch', GlitchProc);
registerProcessor('kd-reso', ResoProc);
registerProcessor('kd-vocal', VocalProc);
