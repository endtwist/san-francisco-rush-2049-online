// web/shell/audio-worklet.js -- the audio output of the web host: plays the float stereo frames the page copies out of the game's
// mixer ring (gcb_audio_render, game/audio/mixer.c) after every frame. A jitter buffer as the Windows host's SDL callback
// (Rush2049-Win/src/audio.c): output starts once `prime` frames (about 50 ms) are queued; a render quantum that cannot be served
// whole plays silence and primes again, so the game's sample stream is never split by a partial underrun.
'use strict';

class RushMixerOutput extends AudioWorkletProcessor {
  constructor() {
    super();
    this.capacity = 1 << 16;                     // stereo frames
    this.ring = new Float32Array(this.capacity * 2);
    this.read = 0;
    this.write = 0;
    this.prime = Math.round(sampleRate * 0.05);
    this.priming = true;
    this.port.onmessage = (e) => this.push(e.data);
  }

  queued() { return (this.write - this.read + this.capacity) % this.capacity; }

  push(samples) {
    const frames = samples.length / 2;
    for (let i = 0; i < frames; i++) {
      if (this.queued() === this.capacity - 1) this.read = (this.read + 1) % this.capacity;   // full: drop the oldest frame
      this.ring[2 * this.write] = samples[2 * i];
      this.ring[2 * this.write + 1] = samples[2 * i + 1];
      this.write = (this.write + 1) % this.capacity;
    }
  }

  process(inputs, outputs) {
    const left = outputs[0][0], right = outputs[0][1] || outputs[0][0];
    const n = left.length;
    if (this.priming && this.queued() >= this.prime) this.priming = false;
    if (this.priming || this.queued() < n) {
      this.priming = true;
      left.fill(0); right.fill(0);
      return true;
    }
    for (let i = 0; i < n; i++) {
      left[i] = this.ring[2 * this.read];
      right[i] = this.ring[2 * this.read + 1];
      this.read = (this.read + 1) % this.capacity;
    }
    return true;
  }
}

registerProcessor('rush-mixer-output', RushMixerOutput);
