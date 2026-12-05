// render2/web/viewer.js — the review viewer: the rebuilt stretch through render2 at a named review camera (cameras.json) or a free
// camera (WASD + drag), for side-by-side checks against the Blender stills.
//   viewer.html?scene=<folder>&cam=f1600_straight&w=1920&h=1080&frames=64&set=exposure_ev:1.2,fog:1&debug=0
// window.r2State: 'loading' | 'ready' (the camera has rendered `frames` frames) | 'error: ...'; window.r2Times: pass -> GPU ms.
(async () => {
  const q = new URLSearchParams(location.search);
  const status = document.getElementById('status');
  const say = (s) => { status.textContent = s; };
  window.r2State = 'loading';
  if (!navigator.gpu) { window.r2State = 'error: no WebGPU'; say('This browser has no WebGPU.'); return; }
  const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
  if (!adapter) { window.r2State = 'error: no adapter'; say('No WebGPU adapter.'); return; }
  const wanted = ['timestamp-query', 'float32-filterable', 'texture-compression-bc', 'rg11b10ufloat-renderable'].filter((f) => adapter.features.has(f));
  const device = await adapter.requestDevice({ requiredFeatures: wanted });
  device.addEventListener('uncapturederror', (e) => console.error('[webgpu] ' + e.error.message));
  const canvas = document.getElementById('render2');
  const w = Number(q.get('w') || innerWidth), h = Number(q.get('h') || innerHeight);
  canvas.width = w; canvas.height = h;
  canvas.style.width = (w / devicePixelRatio) + 'px'; canvas.style.height = (h / devicePixelRatio) + 'px';
  const M = await createRender2({ preinitializedWebGPUDevice: device, print: (s) => console.log(s), printErr: (s) => console.log(s) });
  const format = navigator.gpu.getPreferredCanvasFormat() === 'rgba8unorm' ? 1 : 0;
  if (!M.ccall('r2web_init', 'number', ['string', 'number', 'number', 'number'], ['#render2', w, h, format])) { window.r2State = 'error: init'; return; }
  const scene = q.get('scene') || '../../Rush2049-Mac/Resources/render2/track4';
  M.ccall('r2web_load', null, ['string'], [scene]);
  for (const kv of (q.get('set') || '').split(',').filter(Boolean)) {
    const [k, v] = kv.split(':');
    M.ccall('r2web_set', 'number', ['string', 'number'], [k, Number(v)]);
  }
  if (q.get('debug')) M.ccall('r2web_debug', null, ['number'], [Number(q.get('debug'))]);
  // ?eye=x,y,z&fwd=x,y,z&up=x,y,z&fovy=deg: a camera given in the page's address (the match test: v2b's Blender camera at field 1429)
  const vec = (k) => q.get(k).split(',').map(Number);
  const cams = q.get('eye') ? {} : (await (await fetch(scene + '/cameras.json')).json()).cameras;
  let cam = q.get('eye') ? { eye: vec('eye'), forward: vec('fwd'), up: q.get('up') ? vec('up') : [0, 1, 0], fov_y_deg: Number(q.get('fovy') || 58) }
                         : cams[q.get('cam') || 'f1600_straight'];
  const up = cam.up || [0, 1, 0];
  const free = { eye: cam.eye.slice(), yaw: Math.atan2(cam.forward[0], -cam.forward[2]), pitch: Math.asin(cam.forward[1]) };
  let freeMode = false;
  const keys = new Set();
  addEventListener('keydown', (e) => { keys.add(e.key.toLowerCase()); freeMode = true; });
  addEventListener('keyup', (e) => keys.delete(e.key.toLowerCase()));
  canvas.addEventListener('mousemove', (e) => { if (e.buttons) { freeMode = true; free.yaw += e.movementX * 0.003; free.pitch = Math.max(-1.5, Math.min(1.5, free.pitch - e.movementY * 0.003)); } });
  const frames = Number(q.get('frames') || 48);
  let rendered = 0, last = performance.now(), cpuMs = 0;
  const frame = (now) => {
    const dt = Math.min((now - last) / 1000, 0.1); last = now;
    let eye = cam.eye, fwd = cam.forward;
    if (freeMode) {
      fwd = [Math.sin(free.yaw) * Math.cos(free.pitch), Math.sin(free.pitch), -Math.cos(free.yaw) * Math.cos(free.pitch)];
      const right = [Math.cos(free.yaw), 0, Math.sin(free.yaw)], v = (keys.has('shift') ? 40 : 10) * dt;
      for (let k = 0; k < 3; k++) free.eye[k] += (keys.has('w') ? fwd[k] : 0) * v - (keys.has('s') ? fwd[k] : 0) * v + (keys.has('d') ? right[k] : 0) * v - (keys.has('a') ? right[k] : 0) * v;
      eye = free.eye;
    }
    const fov = (cam.fov_y_deg || 58) * Math.PI / 180;
    const t0 = performance.now();
    M._r2web_frame(dt, eye[0], eye[1], eye[2], fwd[0], fwd[1], fwd[2], up[0], up[1], up[2], fov, 0, 0, 0);
    cpuMs = cpuMs * 0.9 + (performance.now() - t0) * 0.1;
    const ready = M._r2web_ready();
    if (ready) rendered++;
    const times = M.UTF8ToString(M._r2web_pass_times());
    window.r2Times = Object.fromEntries(times.split(';').filter(Boolean).map((kv) => { const [k, v] = kv.split('='); return [k, Number(v)]; }));
    const total = Object.values(window.r2Times).reduce((a, b) => a + b, 0);
    if (!q.has('quiet')) say(ready ? `GPU ${total.toFixed(2)} ms  CPU ${cpuMs.toFixed(2)} ms\n` + times.split(';').join('\n') : `loading ${(M._r2web_progress() * 100).toFixed(0)}%`);
    if (rendered === frames) window.r2State = 'ready';
    if (!ready && Math.floor(now / 3000) !== Math.floor((now - dt * 1000) / 3000)) console.log('[viewer] loading ' + M._r2web_progress().toFixed(3));
    // ?seq=camA,camB,N: once ready, the page steps a moving camera itself (window.r2Seq(i): frame i of N between the two cameras at
    // 60 Hz, resolved when the GPU is done): tools/render2/sequence.mjs screenshots each
    if (ready && q.get('seq') && !window.r2Seq) {
      const [a, b, n] = q.get('seq').split(','), A = cams[a], B = cams[b], N = Number(n);
      const fovSeq = Number(q.get('fov') || 69.02) * Math.PI / 180;
      window.r2Seq = async (i) => {
        const t = Math.min(Math.max(i / (N - 1), 0), 1), e = A.eye.map((v, k) => v + (B.eye[k] - v) * t);
        let f = A.forward.map((v, k) => v + (B.forward[k] - v) * t);
        const l = Math.hypot(...f); f = f.map((v) => v / l);
        M._r2web_frame(1 / 60, e[0], e[1], e[2], f[0], f[1], f[2], 0, 1, 0, fovSeq, 0, 0, 0);
        await device.queue.onSubmittedWorkDone();
        return true;
      };
      window.r2State = 'seq';
      return;
    }
    // ?bench=N: once ready, N frames each waited for on the GPU (render, then the queue's completion): the GPU-bound frame time
    if (ready && q.get('bench') && !benchStarted) { benchStarted = true; runBench(Number(q.get('bench'))); return; }
    requestAnimationFrame(frame);
  };
  let benchStarted = false;
  const runBench = async (n) => {
    const fov = (cam.fov_y_deg || 58) * Math.PI / 180, times = [];
    for (let i = 0; i < n + 20; i++) {
      const t0 = performance.now();
      M._r2web_frame(1 / 60, cam.eye[0], cam.eye[1], cam.eye[2], cam.forward[0], cam.forward[1], cam.forward[2], 0, 1, 0, fov, 0, 0, 0);
      await device.queue.onSubmittedWorkDone();
      if (i >= 20) times.push(performance.now() - t0);
    }
    const s = times.slice().sort((a, b) => a - b);
    const passes = Object.fromEntries(M.UTF8ToString(M._r2web_pass_times()).split(';').filter(Boolean).map((kv) => { const [k, v] = kv.split('='); return [k, Number(v)]; }));
    window.r2Bench = { frames: n, meanMs: s.reduce((a, b) => a + b, 0) / s.length, p50Ms: s[s.length >> 1], p95Ms: s[Math.floor(s.length * 0.95)], passesMs: passes };
  };
  requestAnimationFrame(frame);
})().catch((e) => { window.r2State = 'error: ' + e.message; console.error(e); });
