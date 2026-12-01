// web/test/audio_tap.mjs -- the browser tests' ear on the page's sound: page.addInitScript(audioTap, { gate }) before the page loads.
// window.audioTap() then answers { contexts, state, rms } for the page's first AudioContext, the RMS of the last 4096 samples its mixer
// worklet node (web/shell/audio-worklet.js) put out, through an AnalyserNode beside the destination.
// gate: the browsers' autoplay rule, which headless Chromium does not apply: a context made outside a user gesture starts suspended,
// and its resume() outside a gesture stays pending, as Chrome's does. A gesture is a trusted key, mouse, pointer or touch event, and its
// activation lasts about 5 s (Chrome's transient activation).

/** The init script (it runs in the page: no closure over this module). */
export function audioTap({ gate }) {
  const Real = window.AudioContext;
  if (!Real) return;
  let lastGesture = -1e9;
  for (const ev of ['keydown', 'mousedown', 'pointerdown', 'pointerup', 'touchend'])
    window.addEventListener(ev, (e) => { if (e.isTrusted) lastGesture = performance.now(); }, true);
  const inGesture = () => performance.now() - lastGesture < 5000;
  const contexts = [];
  window.AudioContext = class extends Real {
    constructor(opts) {
      super(opts);
      this.gated = gate && !inGesture();
      if (this.gated) Real.prototype.suspend.call(this);
      this.tap = this.createAnalyser();
      this.tap.fftSize = 4096;
      contexts.push(this);
    }
    resume() {
      if (this.gated && !inGesture()) { console.log('[gate] resume() outside a user gesture: left pending'); return new Promise(() => {}); }
      this.gated = false;
      return Real.prototype.resume.call(this);
    }
  };
  const connect = AudioNode.prototype.connect;
  AudioNode.prototype.connect = function (dst, ...rest) {
    if (this instanceof AudioWorkletNode && this.context.tap) connect.call(this, this.context.tap);
    return connect.call(this, dst, ...rest);
  };
  const samples = new Float32Array(4096);
  window.audioTap = () => {
    const c = contexts[0];
    if (!c) return { contexts: 0, state: 'none', rms: 0 };
    c.tap.getFloatTimeDomainData(samples);
    let sum = 0;
    for (const x of samples) sum += x * x;
    return { contexts: contexts.length, state: c.state, rms: Math.sqrt(sum / samples.length) };
  };
}

/** The loudest RMS the page put out over `ms` (sampled every 150 ms), and its context's state then. */
export async function loudest(page, ms) {
  let max = 0, state = 'none';
  const end = Date.now() + ms;
  while (Date.now() < end) {
    const t = await page.evaluate(() => (window.audioTap ? window.audioTap() : null)).catch(() => null);
    if (t) { state = t.state; if (t.state === 'running') max = Math.max(max, t.rms); }
    await new Promise((r) => setTimeout(r, 150));
  }
  return { state, maxRms: Number(max.toFixed(4)) };
}
