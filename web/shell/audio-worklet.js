// web/shell/audio-worklet.js -- the audio output of the web host: plays the float stereo frames the page copies out of the game's
// mixer ring (gcb_audio_render, game/audio/mixer.c) after every frame. A jitter buffer as the Windows host's SDL callback
// (Rush2049-Win/src/audio.c): output starts once `prime` frames (about 50 ms) are queued; a render quantum that cannot be served
// whole plays silence and primes again, so the game's sample stream is never split by a partial underrun. The prime adapts to the
// page's delivery (setPrime): a page whose pushes come in bursts (a slow machine's frames) gets a deeper buffer, at most 80 ms.
//
// The queue is kept near real time. The page pushes after every display frame, so the queue saw-tooths by a frame's worth of sound;
// what stays queued at the bottom of that saw-tooth is standing latency. It grows whenever the page delivers a burst: a main-thread
// stall followed by a catch-up (the game runs the missed fields at once after the queue has run dry and primed again), or an online
// catch-up after a stall. Nothing consumes faster than real time, so without a trim every such burst stays as delay for the rest of
// the session (1-2 s reported on a laptop). So:
//   - the lowest queue level over each STANDING_WINDOW is the standing latency; above `standingMax` the oldest frames are dropped so
//     that it is `prime` again (with a short crossfade from the last frame played: no click);
//   - a queue above `hardMax` is cut to `prime` at once (a long stall's catch-up);
// and every STATS_EVERY the processor posts its queue depth and counts to the page (shell.js window.rushAudioStats).
//
// An online match whose clock the host slows (a slow peer: online/lib/protocol/types.ts TimelineClock) makes fewer samples a second:
// the worker says so ({ speed }), and the queue plays that much slower (linear interpolation between frames), a pitch a few percent
// lower, so that it neither runs dry nor needs trims.
'use strict';

const STANDING_WINDOW = 0.5;   // s
const STATS_EVERY = 0.25;      // s
const FADE_FRAMES = 64;

class RushMixerOutput extends AudioWorkletProcessor {
  constructor(options) {
    super();
    // processorOptions.trim false (?RUSH_AUDIO_TRIM=0): no trims, the queue as it was before them (for before/after measurements)
    this.trim = !(options && options.processorOptions && options.processorOptions.trim === false);
    this.capacity = 1 << 16;                     // stereo frames
    this.ring = new Float32Array(this.capacity * 2);
    this.read = 0;
    this.write = 0;
    // the jitter buffer adapts to how bursty the page's pushes are: each underrun raises the prime by 10 ms (at most 80 ms), each
    // 5 s without one lowers it by 10 ms (at least 50 ms); the trims keep the standing queue near it
    this.primeMin = Math.round(sampleRate * 0.05);
    this.primeMax = Math.round(sampleRate * 0.08);   // a slow machine's prime stays under 80 ms: its queue under ~130 ms with a push on top
    this.primeStep = Math.round(sampleRate * 0.01);
    this.calmFrames = 0;
    this.setPrime(this.primeMin);
    this.priming = true;
    this.windowFrames = Math.round(sampleRate * STANDING_WINDOW);
    this.windowLeft = this.windowFrames;
    this.windowMin = Infinity;
    this.statsEvery = Math.round(sampleRate * STATS_EVERY);
    this.statsLeft = this.statsEvery;
    this.lastLeft = 0;
    this.lastRight = 0;
    this.fade = 0;                               // frames of crossfade left after a trim
    this.fadeFromLeft = 0;
    this.fadeFromRight = 0;
    this.stats = { queuedMax: 0, trims: 0, trimmedFrames: 0, underruns: 0, overflowFrames: 0 };
    this.speed = 1;                              // queued frames played per output frame
    this.frac = 0;                               // the play position between frame `read` and the next one
    // the samples come from the page (after its frames), or from a worker that runs the mixer itself (the online match's simulation):
    // that one hands over a port of its own ({ feed }), whose messages are samples too
    this.port.onmessage = (e) => {
      if (e.data && e.data.feed) e.data.feed.onmessage = (m) => this.take(m.data);
      else this.take(e.data);
    };
  }

  queued() { return (this.write - this.read + this.capacity) % this.capacity; }

  take(data) {
    if (data && data.speed !== undefined) this.speed = Math.min(1, Math.max(0.5, Number(data.speed) || 1));
    else this.push(data);
  }

  /** The queued frames n output frames take at the play speed (and the one after the last, which the interpolation reads). */
  needed(n) { return this.speed === 1 ? n : Math.ceil(this.frac + n * this.speed) + 1; }

  /** The queue output starts at; the standing level kept (prime + 20 ms) and the cut level (at least 200 ms). */
  setPrime(frames) {
    this.prime = frames;
    this.standingMax = frames + Math.round(sampleRate * 0.02);
    this.hardMax = Math.max(Math.round(sampleRate * 0.2), 2 * frames);
  }

  push(samples) {
    const frames = samples.length / 2;
    for (let i = 0; i < frames; i++) {
      if (this.queued() === this.capacity - 1) {   // full: drop the oldest frame
        this.read = (this.read + 1) % this.capacity;
        this.stats.overflowFrames++;
      }
      this.ring[2 * this.write] = samples[2 * i];
      this.ring[2 * this.write + 1] = samples[2 * i + 1];
      this.write = (this.write + 1) % this.capacity;
    }
    if (this.trim && this.queued() > this.hardMax) this.dropOldest(this.queued() - this.prime);
  }

  /** Drop the `frames` oldest queued frames, crossfading from the last frame played. */
  dropOldest(frames) {
    if (frames <= 0) return;
    this.read = (this.read + frames) % this.capacity;
    this.stats.trims++;
    this.stats.trimmedFrames += frames;
    this.fade = FADE_FRAMES;
    this.fadeFromLeft = this.lastLeft;
    this.fadeFromRight = this.lastRight;
    this.restartWindow();
  }

  restartWindow() {
    this.windowMin = Infinity;
    this.windowLeft = this.windowFrames;
  }

  process(inputs, outputs) {
    const left = outputs[0][0], right = outputs[0][1] || outputs[0][0];
    const n = left.length;
    const q = this.queued();
    if (q > this.stats.queuedMax) this.stats.queuedMax = q;
    if (this.priming && q >= this.prime) this.priming = false;
    if (this.priming || q < this.needed(n)) {
      if (!this.priming) {
        this.stats.underruns++;
        this.setPrime(Math.min(this.primeMax, this.prime + this.primeStep));
        this.calmFrames = 0;
      }
      this.priming = true;
      left.fill(0); right.fill(0);
      this.lastLeft = this.lastRight = 0;
      this.restartWindow();
    } else {
      for (let i = 0; i < n; i++) {
        let l = this.ring[2 * this.read], r = this.ring[2 * this.read + 1];
        if (this.speed !== 1) {
          const next = (this.read + 1) % this.capacity, f = this.frac;
          l += (this.ring[2 * next] - l) * f;
          r += (this.ring[2 * next + 1] - r) * f;
        }
        if (this.fade > 0) {
          const w = this.fade / FADE_FRAMES;
          l = l * (1 - w) + this.fadeFromLeft * w;
          r = r * (1 - w) + this.fadeFromRight * w;
          this.fade--;
        }
        left[i] = l;
        right[i] = r;
        if (this.speed === 1) this.read = (this.read + 1) % this.capacity;
        else {
          this.frac += this.speed;
          const whole = Math.floor(this.frac);
          this.frac -= whole;
          this.read = (this.read + whole) % this.capacity;
        }
      }
      this.lastLeft = left[n - 1];
      this.lastRight = right[n - 1];
      this.calmFrames += n;
      if (this.calmFrames >= 5 * sampleRate) {
        this.calmFrames = 0;
        this.setPrime(Math.max(this.primeMin, this.prime - this.primeStep));
      }
      this.windowMin = Math.min(this.windowMin, this.queued());
      this.windowLeft -= n;
      if (this.windowLeft <= 0) {
        if (this.trim && this.windowMin > this.standingMax) this.dropOldest(this.windowMin - this.prime);
        else this.restartWindow();
      }
    }
    this.statsLeft -= n;
    if (this.statsLeft <= 0) {
      this.statsLeft = this.statsEvery;
      this.port.postMessage({ queued: this.queued(), prime: this.prime, sampleRate, ...this.stats });
      this.stats.queuedMax = 0;
    }
    return true;
  }
}

registerProcessor('rush-mixer-output', RushMixerOutput);
