// render2/web/r2_game.js — render2 in the game's page (RUSH_RENDER=wgpu): a WebGPU canvas under the game's WebGL canvas, render2's
// module on it, and globalThis.rushRender2, which the game's renderer calls each frame inside the rebuilt stretch
// (Rush2049-Win/src/hle_render2.c): the camera and the cars in; render2 draws the world and the cars, the game's canvas (made
// transparent) only the HUD over it. Without WebGPU, or until render2 has loaded, ready() is false and the game draws as before.
// Staged into web/build/render2/ by render2/web/stage.sh (the module, this file, the scene, the cars' models).
(() => {
  const base = new URL('render2/', document.baseURI).href;

  // the game canvas's WebGL context with an alpha channel (premultiplied): what it leaves clear shows render2's canvas
  function transparentContext(canvas) {
    const getContext = canvas.getContext.bind(canvas);
    canvas.getContext = (type, attrs) => getContext(type, type === 'webgl2' || type === 'webgl' ? { ...(attrs || {}), alpha: true, premultipliedAlpha: true } : attrs);
  }

  function loadScript(src) {
    return new Promise((resolve, reject) => {
      const s = document.createElement('script');
      s.src = src; s.onload = resolve; s.onerror = () => reject(new Error('cannot load ' + src));
      document.head.appendChild(s);
    });
  }

  // RGBA5551 -> sRGB-encoded rgb 0..1 (the pack's paint maps add the paints in the texture's encoding)
  const paint5551 = (c) => [((c >> 11) & 31) / 31, ((c >> 6) & 31) / 31, ((c >> 1) & 31) / 31];

  globalThis.rushRender2Setup = async (gameCanvas) => {
    transparentContext(gameCanvas);
    if (!navigator.gpu) { console.log('[render2] this browser has no WebGPU: the game renders as before'); return false; }
    const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
    if (!adapter) { console.log('[render2] no WebGPU adapter: the game renders as before'); return false; }
    const wanted = ['timestamp-query', 'float32-filterable'].filter((f) => adapter.features.has(f));
    const device = await adapter.requestDevice({ requiredFeatures: wanted });
    device.addEventListener('uncapturederror', (e) => console.error('[webgpu] ' + e.error.message));
    device.lost.then((info) => { console.error('[render2] device lost: ' + info.message); state.lost = true; });
    // the WebGPU canvas: the game canvas's twin, one layer below it
    const canvas = document.createElement('canvas');
    canvas.id = 'render2';
    canvas.setAttribute('aria-hidden', 'true');
    gameCanvas.parentNode.insertBefore(canvas, gameCanvas);
    const follow = () => {
      const r = gameCanvas.getBoundingClientRect(), p = gameCanvas.offsetParent ? gameCanvas.offsetParent.getBoundingClientRect() : { left: 0, top: 0 };
      Object.assign(canvas.style, { position: 'absolute', left: (r.left - p.left) + 'px', top: (r.top - p.top) + 'px', width: r.width + 'px',
                                    height: r.height + 'px', zIndex: 0, pointerEvents: 'none', background: '#000' });
      gameCanvas.style.position = gameCanvas.style.position || 'relative';
      gameCanvas.style.zIndex = 1;
      gameCanvas.style.background = 'transparent';
    };
    new ResizeObserver(follow).observe(gameCanvas);
    addEventListener('resize', follow);
    follow();
    await loadScript(base + 'render2.js');
    const M = await createRender2({ preinitializedWebGPUDevice: device, locateFile: (f) => base + f, print: (s) => console.log(s), printErr: (s) => console.log(s) });
    canvas.width = gameCanvas.width; canvas.height = gameCanvas.height;
    const format = navigator.gpu.getPreferredCanvasFormat() === 'rgba8unorm' ? 1 : 0;
    if (!M.ccall('r2web_init', 'number', ['string', 'number', 'number', 'number'], ['#render2', canvas.width, canvas.height, format])) return false;
    M.ccall('r2web_load', null, ['string'], [base + 'scene/track4']);
    const state = { lost: false, models: new Map(), cars: [], last: performance.now() };
    const records = M._malloc(30 * 4 * 16);
    globalThis.rushRender2 = {
      ready: () => !state.lost && M._r2web_ready() === 1,
      carsBegin: () => { state.cars.length = 0; },
      car: (name, colors, world) => {
        if (!state.models.has(name)) state.models.set(name, M.ccall('r2web_car_model', 'number', ['string'], [base + 'cars/' + name + '@paint.glb']));
        state.cars.push({ model: state.models.get(name), colors, world });
      },
      frame: (eye, forward, up, fovY) => {
        if (canvas.width !== gameCanvas.width || canvas.height !== gameCanvas.height) {
          canvas.width = gameCanvas.width; canvas.height = gameCanvas.height;
          M._r2web_resize(canvas.width, canvas.height);
        }
        const n = Math.min(state.cars.length, 16), f = new Float32Array(30 * n);
        state.cars.slice(0, n).forEach((c, i) => {
          f[i * 30] = c.model;
          f.set(c.world, i * 30 + 1);
          c.colors.forEach((col, k) => f.set(paint5551(col), i * 30 + 17 + k * 3));
        });
        M.HEAPF32.set(f, records >> 2);
        M._r2web_cars(records, n);
        const now = performance.now(), dt = Math.min((now - state.last) / 1000, 0.1);
        state.last = now;
        M._r2web_frame(dt, eye[0], eye[1], eye[2], forward[0], forward[1], forward[2], up[0], up[1], up[2], fovY);
        return 1;
      },
      passTimes: () => M.UTF8ToString(M._r2web_pass_times()),
      set: (name, value) => M.ccall('r2web_set', 'number', ['string', 'number'], [name, value]),
    };
    console.log('[render2] ready on ' + (adapter.info ? adapter.info.vendor + ' ' + adapter.info.architecture : 'WebGPU'));
    return true;
  };
})();
