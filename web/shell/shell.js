// web/shell/shell.js -- the page side of the web host (web/src/web_main.c): the loop, the Gamepad API, audio, the Controller
// Pak's IndexedDB folder, the settings from the URL. Loaded before rush2049.data.js (the resources bundle, cached in IndexedDB by
// Emscripten's file packager: --use-preload-cache) and rush2049.js (the game).
//
// Settings: the other hosts' environment variables, from the URL query. ?RUSH_VENUE=track1&RUSH_CAR=2 is the developer quick
// start, ?RUSH_SHOT=120:attract.png captures display frame 120 (the PNG is offered for download; window.rushShots lists them),
// ?RUSH_FIXEDSTEP=1 runs one field per display frame, ?RUSH_WINDOW_SIZE=1500x940 sets the drawing size,
// ?RUSH_BOOT_SCRIPT_LINES=300 1000 0 0 6 presses START at field 300 (a pad script, lines separated by ';'). No query: the game's own
// power-on boot.
'use strict';

(function () {
  const statusLine = document.getElementById('status');
  const canvas = document.getElementById('canvas');
  const query = new URLSearchParams(location.search);
  const settings = {};
  for (const [k, v] of query) if (/^RUSH_[A-Z0-9_]+$/.test(k)) settings[k] = v;

  function status(text) { statusLine.textContent = text; }

  // RUSH_WINDOW_SIZE=WxH: the drawing size (default 640x480; the Mac app's window size makes captures comparable pixel for pixel)
  const size = /^(\d+)x(\d+)$/.exec(settings.RUSH_WINDOW_SIZE || '');
  if (size) {
    canvas.width = Number(size[1]); canvas.height = Number(size[2]);
    canvas.style.aspectRatio = size[1] + ' / ' + size[2];
  }

  // ---- the Gamepad API, "standard" mapping -> HostGamepad (Rush2049-Win/src/game.h HOST_PAD_* bit order)
  // standard indices: 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 LT, 7 RT, 9 Start, 12-15 D-pad up / down / left / right; axes 0-3 LX LY RX RY (down +)
  const STANDARD_TO_HOST = [[0, 0], [1, 1], [2, 2], [3, 3], [4, 4], [5, 5], [9, 6], [12, 7], [13, 8], [14, 9], [15, 10]];
  let gamepadIndex = -1;
  function firstStandardPad() {
    const pads = navigator.getGamepads ? navigator.getGamepads() : [];
    for (const p of pads) if (p && p.connected && p.mapping === 'standard') return p;
    return null;
  }
  function pollGamepad() {
    const p = firstStandardPad();
    if (!p) { if (gamepadIndex >= 0) { gamepadIndex = -1; Module._web_set_gamepad(0, 0, 0, 0, 0, 0, 0, 0); } return; }
    if (p.index !== gamepadIndex) { gamepadIndex = p.index; console.log('[input] gamepad connected: ' + p.id); }
    let bits = 0;
    for (const [standard, host] of STANDARD_TO_HOST) if (p.buttons[standard] && p.buttons[standard].pressed) bits |= 1 << host;
    const axis = (i) => (p.axes[i] || 0);
    const trigger = (i) => (p.buttons[i] ? p.buttons[i].value : 0);
    Module._web_set_gamepad(1, bits >>> 0, axis(0), -axis(1), axis(2), -axis(3), trigger(6), trigger(7));
  }
  function rumble(on) {
    const p = firstStandardPad();
    const act = p && p.vibrationActuator;
    if (!act) return;
    if (on) act.playEffect('dual-rumble', { duration: 1000, strongMagnitude: 0.75, weakMagnitude: 0.75 }).catch(() => {});
    else if (act.reset) act.reset().catch(() => {});
  }

  // ---- audio: an AudioWorklet fed from the mixer's ring (gcb_audio_render) after every frame
  const audio = { ctx: null, node: null, starting: false };
  const AUDIO_PULL_FRAMES = 2048;   // web_main.c WEB_AUDIO_FRAMES
  async function audioStart() {
    if (audio.ctx || audio.starting || settings.RUSH_AUDIO === '0' || !window.AudioContext) return;
    audio.starting = true;
    try {
      const ctx = new AudioContext({ sampleRate: 48000, latencyHint: 'interactive' });
      await ctx.audioWorklet.addModule('audio-worklet.js');
      const node = new AudioWorkletNode(ctx, 'rush-mixer-output', { numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2] });
      node.connect(ctx.destination);
      if (ctx.state !== 'running') await ctx.resume();
      Module._web_audio_start(ctx.sampleRate);
      audio.ctx = ctx; audio.node = node;
    } catch (e) {
      console.warn('[audio] unavailable: ' + e);
    }
    audio.starting = false;
  }
  function audioPump() {
    if (!audio.node) return;
    const base = Module._web_audio_buffer_address() >>> 2;
    let avail = Module._web_audio_buffered();
    while (avail > 0) {
      const n = Module._web_audio_pull(Math.min(avail, AUDIO_PULL_FRAMES));
      const samples = Module.HEAPF32.slice(base, base + 2 * n);
      audio.node.port.postMessage(samples, [samples.buffer]);
      avail -= n;
    }
  }
  // browsers start audio only after a user gesture (or with an autoplay policy that allows it: headless test runs)
  for (const ev of ['keydown', 'pointerdown', 'gamepadconnected']) window.addEventListener(ev, audioStart);

  // ---- the Controller Pak's folder: IndexedDB (IDBFS), loaded before the game starts, saved after the game writes it
  let pakWrites = 0, pakSaving = false;
  function pakSave() {
    const w = Module._web_pak_writes();
    if (w === pakWrites || pakSaving) return;
    pakWrites = w; pakSaving = true;
    FS.syncfs(false, (err) => { pakSaving = false; if (err) console.warn('[pak] save failed: ' + err); });
  }

  // ---- captures (RUSH_SHOT): web_main.c writes /shots/<name>
  window.rushShots = [];
  function shot(path, frame, field) {
    const bytes = FS.readFile(path);
    const name = path.split('/').pop();
    window.rushShots.push({ name, frame, field, png: bytes });
    if (!navigator.webdriver) {
      const a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([bytes], { type: 'image/png' }));
      a.download = name;
      a.click();
    }
  }

  // ---- the loop: one web_frame per display refresh
  let frames = 0;
  function frame() {
    pollGamepad();
    Module._web_frame();
    audioPump();
    pakSave();
    frames++;
    if (frames % 30 === 0) status('field ' + Module._web_field() + (audio.ctx ? '' : '  (press a key or click for sound)'));
    requestAnimationFrame(frame);
  }

  window.Module = {
    canvas,
    arguments: [],
    preRun: [function () {
      ENV.RUSH_RESOURCES = '/res';
      for (const k in settings) ENV[k] = settings[k];
      // RUSH_BOOT_SCRIPT_LINES: a pad script (tools/playable/scripts format, lines separated by ';') for unattended runs
      if (settings.RUSH_BOOT_SCRIPT_LINES) {
        FS.writeFile('/boot_script.txt', settings.RUSH_BOOT_SCRIPT_LINES.split(';').join('\n') + '\n');
        ENV.RUSH_BOOT_SCRIPT = '/boot_script.txt';
      }
      FS.mkdir('/shots');
      FS.mkdir('/pak');
      FS.mount(IDBFS, {}, '/pak');
      Module.addRunDependency('pak');
      FS.syncfs(true, (err) => {
        if (err) console.warn('[pak] load failed: ' + err);
        Module.removeRunDependency('pak');
      });
    }],
    setStatus: (text) => { if (text) status(text); },
    print: (text) => console.log(text),
    printErr: (text) => console.log(text),
    webRumble: rumble,
    webShot: shot,
    webReady: () => {
      status('running');
      canvas.focus();
      window.rushReady = true;
      audioStart();
      requestAnimationFrame(frame);
    },
  };
})();
