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
    const wanted = ['timestamp-query', 'float32-filterable', 'texture-compression-bc'].filter((f) => adapter.features.has(f));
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
    // RUSH_REBUILD=0: the game's own track remastered in place (no world model: scene/inplace), else the rebuilt stretch's scene
    const inPlace = new URLSearchParams(location.search).get('RUSH_REBUILD') === '0';
    M.ccall('r2web_load', null, ['string'], [base + (inPlace ? 'scene/inplace' : 'scene/track4')]);
    const state = { lost: false, models: new Map(), cars: [], meshes: new Map(), parts: [], idle: 0, trackCap: 0, trackV: 0, trackB: 0, last: performance.now() };
    const records = M._malloc(33 * 4 * 16), partRecords = M._malloc(17 * 4 * 128);
    const stats = { r2: 0, playerDrawn: 0, playerMissing: 0, noCarNear: 0, noCarCalls: 0, noCarWithin60m: 0, noCarOnGameScreen: 0, game: 0, idleHidden: 0, missingLog: 0, clipEye: 0, clipCar: 0, clipEyeAt: null, clipCarAt: null, clipLog: [] };
    const clipBuf = M._malloc(12 * 4);
    const groundSamples = globalThis.r2GroundSamples = [];
    // a display frame without a render2 frame or a game frame of the look (a menu, the results): render2's canvas hides too
    const watch = () => {
      if (++state.idle > 2 && canvas.style.visibility !== 'hidden') { canvas.style.visibility = 'hidden'; gameCanvas.style.opacity = ''; stats.idleHidden++; }
      requestAnimationFrame(watch);
    };
    // the HUD composited by render2 (one canvas; ?RUSH_RENDER2_HUD=gl keeps the game's canvas on top instead)
    const hud = new URLSearchParams(location.search).get('RUSH_RENDER2_HUD') !== 'gl';
    M.r2OverlaySource = gameCanvas;
    const shotFields = new Map((new URLSearchParams(location.search).get('RUSH_SHOT') || '').split(',').filter(Boolean)
      .map((e) => { const [f, n] = e.split(':'); return [Number(f), n]; }));
    const r2Shots = globalThis.r2Shots = {};
    // RUSH_SHOT_FIELDS=first:step:count (the parity judge, tools/parity/replay.mjs): at those game fields render2's picture and what it drew
    // it from (the camera, each car as drawn and its contact with the rebuilt ground), as globalThis.rushR2Shots
    const fieldShots = ((q) => { const m = /^(\d+):(\d+):(\d+)$/.exec(q || ''); return m ? { first: +m[1], step: +m[2], count: +m[3], done: 0 } : null; })(
      new URLSearchParams(location.search).get('RUSH_SHOT_FIELDS'));
    const contactBuf = M._malloc(16 * 26 * 4);
    // RUSH_CONTACT_LOG=1 (tools/contact/gap.py through tools/parity/replay.mjs): every render2 frame, each game wheel near the eye against
    // the ground render2 draws (render2/src/r2_contact.c, WF floats each), as globalThis.rushContacts [{field, w: [...]}]
    const contactLog = new URLSearchParams(location.search).get('RUSH_CONTACT_LOG') === '1';
    const WF = 30;   // floats per wheel (render2_wheel_contacts)
    const wheelBuf = M._malloc(64 * WF * 4), gameWheelBuf = M._malloc(64 * 4 * 4);
    // RUSH_R2_LOWCAM=1 (debug, off by default; review clips only): render2 draws from a low camera beside the car nearest the game's
    // eye, 35 cm over the ground under its wheels (and at least 25 cm over the ground drawn under the camera), 3.2 m to its side and a little behind, looking at its wheels (the game's camera and
    // everything it decides are untouched; the game draws from its own camera, render2 only looks from elsewhere)
    const lowCam = new URLSearchParams(location.search).get('RUSH_R2_LOWCAM') === '1';
    const lowState = { pos: null, dir: null, ground: null };
    const lowCamera = (eye, n) => {
      let best = -1, bd = 1e9;
      for (let i = 0; i < n; i++) {
        const w = state.cars[i].world, d = (w[12] - eye[0]) ** 2 + (w[13] - eye[1]) ** 2 + (w[14] - eye[2]) ** 2;
        if (state.cars[i].model >= 0 && d < bd) { bd = d; best = i; }
      }
      if (best < 0) return null;
      const w = state.cars[best].world, p = [w[12], w[13], w[14]];
      if (lowState.pos) {
        const d = [p[0] - lowState.pos[0], 0, p[2] - lowState.pos[2]], l = Math.hypot(d[0], d[2]);
        if (l > 0.02) { const nd = [d[0] / l, 0, d[2] / l]; lowState.dir = lowState.dir ? [lowState.dir[0] * 0.9 + nd[0] * 0.1, 0, lowState.dir[2] * 0.9 + nd[2] * 0.1] : nd; }
      }
      lowState.pos = p;
      if (!lowState.dir) return null;
      const dl = Math.hypot(lowState.dir[0], lowState.dir[2]), f = [lowState.dir[0] / dl, 0, lowState.dir[2] / dl], r = [-f[2], 0, f[0]];
      const nw = M._r2web_wheel_contacts(wheelBuf, 64), wc = M.HEAPF32.subarray(wheelBuf >> 2, (wheelBuf >> 2) + WF * nw);
      let g = null;
      for (let k = 0; k < nw; k++) {
        const o = wc.subarray(WF * k, WF * k + WF);
        if (Math.hypot(o[1] - p[0], o[3] - p[2]) < 3 && Number.isFinite(o[14])) g = g === null ? o[14] : Math.min(g, o[14]);
      }
      if (g !== null) lowState.ground = lowState.ground === null ? g : lowState.ground * 0.8 + g * 0.2;
      const gy = lowState.ground === null ? p[1] - 0.5 : lowState.ground;
      const e = [p[0] + r[0] * 3.2 - f[0] * 1.2, gy + 0.35, p[2] + r[2] * 3.2 - f[2] * 1.2];
      // never under the ground drawn where the camera stands (a kerb, a pavement, a bank beside the road is higher than the road under the
      // wheels): at least 25 cm over the highest surface within 3 m over it, and over the surface a third and two thirds of the way to
      // the car (the near plane would cut a rise between)
      for (const t of [0, 1 / 3, 2 / 3]) {
        const x = e[0] + (p[0] - e[0]) * t, z = e[2] + (p[2] - e[2]) * t;
        const sy = M._r2web_surface_height(x, z, e[1] + 3);
        if (Number.isFinite(sy) && e[1] < sy + 0.25) e[1] = sy + 0.25;
      }
      const t = [p[0], gy + 0.25, p[2]], fw = [t[0] - e[0], t[1] - e[1], t[2] - e[2]], fl = Math.hypot(...fw);
      return { eye: e, forward: fw.map((v) => v / fl), up: [0, 1, 0] };
    };
    if (contactLog) globalThis.rushContacts = [];
    requestAnimationFrame(watch);
    globalThis.rushRender2 = {
      ready: () => !state.lost && M._r2web_ready() === 1,
      carsBegin: () => { state.cars.length = 0; state.parts.length = 0; },
      // a body of the pack's (true: render2 draws it; false: its model is not loaded, or there is none: the game sends its geometry)
      car: (name, colors, world, tint) => {
        if (!state.models.has(name)) state.models.set(name, M.ccall('r2web_car_model', 'number', ['string'], [base + 'cars/' + name + '@paint.glb']));
        const model = state.models.get(name);
        if ((state.paintLogged = (state.paintLogged || 0) + 1) <= 12) console.log('[render2] car ' + name + ' paints ' + colors.map((c) => paint5551(c).map((v) => v.toFixed(2)).join(' ')).join(' | ') + ' raw ' + colors.join(','));
        if (model < 0 || !M._r2web_car_ready(model) || state.cars.length >= 16) return false;
        state.cars.push({ model, colors, world, tint, brake: 0, headlights: 0 });
        return true;
      },
      // the last car's lights: the game's brake lights (0 / 1), the headlights (night)
      carLights: (brake, headlights) => { const c = state.cars[state.cars.length - 1]; if (c) { c.brake = brake; c.headlights = headlights; } },
      // the game's wheels (Rush2049-Win/src/hle_render2.c): a mesh per object and level of detail, sent again as the host gathers more of
      // its triangles over frames (a frame holds only the faces turned to the camera), rebuilt in its own slot; then placed each frame
      hasMesh: (key, triangles) => { const m = state.meshes.get(key); return m && m.triangles >= triangles ? 1 : 0; },
      mesh: (key, triangles, bytes, kind) => {
        const p = M._malloc(bytes.length);
        M.HEAPU8.set(bytes, p);
        const old = state.meshes.get(key);
        const id = old ? M._r2web_mesh_replace(old.id, p, bytes.length, kind) : M._r2web_mesh(p, bytes.length, kind);
        M._free(p);
        if (id >= 0) state.meshes.set(key, { id, triangles });
      },
      // the game's tyres this frame (Rush2049-Win/src/hle_render2.c: 4 floats each, glTF metres: contact point, height over the road)
      wheels: (records, count) => {
        const n = Math.min(count, 64);
        M.HEAPF32.set(records.subarray(0, n * 4), gameWheelBuf >> 2);
        M._r2web_game_wheels(gameWheelBuf, n);
      },
      // a part; a body (CAR*FRAME1: the game's own geometry) also stands for its car (its lights, its ground): carLights follow it
      part: (key, world) => {
        const m = state.meshes.get(key);
        if (!m || state.parts.length >= 128) return;
        state.parts.push({ mesh: m.id, world });
        if (/^CAR\d+FRAME1#/.test(key) && state.cars.length < 16) state.cars.push({ model: -1, mesh: m.id, colors: [0, 0, 0], world, brake: 0, headlights: 0 });
      },
      // player: the car nearest the eye drawn this frame (1), not (0), no car near the eye (-1): stats() counts them
      frame: (eye, forward, up, fovY, player, projection, field) => {
        if (lowCam) { const lc = lowCamera(eye, Math.min(state.cars.length, 16)); if (lc) { eye = lc.eye; forward = lc.forward; up = lc.up; projection = [0, 0, 0]; } }
        stats.r2++;
        if (player === 1) stats.playerDrawn++; else if (player === 0) { stats.playerMissing++; if (stats.missingLog++ < 20) console.log('[render2] player car missing: render2 frame ' + stats.r2); }
        else { stats.noCarNear++; if (player === -1) stats.noCarCalls++; else if (player === -2) stats.noCarWithin60m++; else stats.noCarOnGameScreen++; }
        state.idle = 0;
        if (canvas.style.visibility !== 'visible') canvas.style.visibility = 'visible';
        if (canvas.width !== gameCanvas.width || canvas.height !== gameCanvas.height) {
          canvas.width = gameCanvas.width; canvas.height = gameCanvas.height;
          M._r2web_resize(canvas.width, canvas.height);
        }
        const n = Math.min(state.cars.length, 16), f = new Float32Array(33 * n);
        state.cars.slice(0, n).forEach((c, i) => {
          f[i * 33] = c.model;
          f.set(c.world, i * 33 + 1);
          c.colors.forEach((col, k) => f.set(paint5551(col), i * 33 + 17 + k * 3));
          f[i * 33 + 26] = c.brake; f[i * 33 + 27] = c.headlights; f[i * 33 + 29] = c.mesh === undefined ? -1 : c.mesh;
          f.set(c.tint || [1, 1, 1], i * 33 + 30);
        });
        M.HEAPF32.set(f, records >> 2);
        M._r2web_cars(records, n);
        const np = state.parts.length, pf = new Float32Array(17 * np);
        state.parts.forEach((q, i) => { pf[i * 17] = q.mesh; pf.set(q.world, i * 17 + 1); });
        M.HEAPF32.set(pf, partRecords >> 2);
        M._r2web_parts(partRecords, np);
        const now = performance.now(), dt = Math.min((now - state.last) / 1000, 0.1);
        state.last = now;
        const pr = projection || [0, 0, 0];
        // after the game's renderer has drawn the HUD on its (transparent, invisible) canvas in this same task: the HUD into render2's
        // overlay, then render2's frame: one visible canvas
        queueMicrotask(() => {
          if (hud) M._r2web_overlay();
          M._r2web_frame(dt, eye[0], eye[1], eye[2], forward[0], forward[1], forward[2], up[0], up[1], up[2], fovY, pr[0], pr[1], pr[2]);
          // the rebuilt street's solids in the game's open space (the scene lane's list): the eye, the player's car
          // RUSH_SHOT's fields: render2's own picture (HUD in it) at that very frame, as window.r2Shots[name] (PNG bytes)
          const shotName = shotFields.get(field);
          if (shotName && !(shotName in r2Shots)) {
            r2Shots[shotName] = null;
            canvas.toBlob((b) => b && b.arrayBuffer().then((a) => { r2Shots[shotName] = new Uint8Array(a); }), 'image/png');
          }
          if (fieldShots && fieldShots.done < fieldShots.count && field >= fieldShots.first + fieldShots.step * fieldShots.done) {
            const want = fieldShots.first + fieldShots.step * fieldShots.done;
            while (fieldShots.done < fieldShots.count && fieldShots.first + fieldShots.step * fieldShots.done <= field) fieldShots.done++;
            const nc = M._r2web_car_contacts(contactBuf, 16);
            const ct = Array.from(M.HEAPF32.subarray(contactBuf >> 2, (contactBuf >> 2) + 26 * nc)).map((v) => (Number.isFinite(v) ? +v.toFixed(4) : null));
            const cars = [];
            for (let i = 0; i < nc; i++) {
              const o = ct.slice(26 * i, 26 * i + 26);
              if (o[3] !== 1) continue;
              cars.push({ index: i, lift: o[0], gap: o[1], contacts: o[2], lo: o.slice(4, 7), hi: o.slice(7, 10), world: o.slice(10, 26),
                          colors: state.cars[i] ? state.cars[i].colors : null });
            }
            const c2 = document.createElement('canvas');
            c2.width = canvas.width; c2.height = canvas.height;
            c2.getContext('2d').drawImage(canvas, 0, 0);
            M._r2web_clips(clipBuf);
            const info = { name: `f${String(want).padStart(6, '0')}.png`, field, want, eye, forward, up, fovY, projection: pr, width: canvas.width,
                           height: canvas.height, player, cars, clip: Array.from(M.HEAPF32.subarray(clipBuf >> 2, (clipBuf >> 2) + 12)) };
            c2.toBlob((b) => b && b.arrayBuffer().then((a) => { (globalThis.rushR2Shots ||= []).push({ ...info, png: new Uint8Array(a) }); }), 'image/png');
          }
          if (contactLog && globalThis.rushContacts.length < 200000) {
            const nw = M._r2web_wheel_contacts(wheelBuf, 64);
            const w = Array.from(M.HEAPF32.subarray(wheelBuf >> 2, (wheelBuf >> 2) + WF * nw)).map((v) => (Number.isFinite(v) ? +v.toFixed(4) : null));
            globalThis.rushContacts.push({ field, eye: eye.map((v) => +v.toFixed(3)), n: WF, w });
          }
          M._r2web_clips(clipBuf);
          const cf = M.HEAPF32.subarray(clipBuf >> 2, (clipBuf >> 2) + 12);
          if (cf[7] > 0.5 && groundSamples.length < 50000) groundSamples.push([+cf[8].toFixed(2), +cf[9].toFixed(2), +cf[10].toFixed(2), +cf[11].toFixed(3)]);
          if (cf[0] & 1) { stats.clipEye++; stats.clipEyeAt = [cf[1], cf[2], cf[3]].map((v) => +v.toFixed(1)); if (stats.clipLog.length < 2000) stats.clipLog.push(['eye', field, ...stats.clipEyeAt]); }
          if (cf[0] & 2) { stats.clipCar++; stats.clipCarAt = [cf[4], cf[5], cf[6]].map((v) => +v.toFixed(1)); if (stats.clipLog.length < 2000) stats.clipLog.push(['car', field, ...stats.clipCarAt]); }
        });
        if (hud && gameCanvas.style.opacity !== '0') gameCanvas.style.opacity = '0';
        return 1;
      },
      // the game drew this frame itself (outside the stretch): render2's canvas, last frame's picture, hides
      gameFrame: () => { stats.game++; if (canvas.style.visibility !== 'hidden') canvas.style.visibility = 'hidden'; if (gameCanvas.style.opacity === '0') gameCanvas.style.opacity = ''; },
      stats: () => ({ ...stats, clipLog: stats.clipLog.slice() }),
      resetStats: () => { for (const k in stats) stats[k] = typeof stats[k] === 'number' ? 0 : Array.isArray(stats[k]) ? [] : null; },
      // the game's own track (Rush2049-Win/src/hle_render2.c send_track): textures once, then each frame's triangles
      trackTexture: (w, h, texels) => {
        const p = M._malloc(texels.length);
        M.HEAPU8.set(texels, p);
        const id = M._r2web_track_texture(p, w, h);
        M._free(p);
        // (RUSH_CONTACT_LOG=1: each game track texture as render2 numbered it, for the obstruction list: tools/contact/obstructions.py)
        if (contactLog && id >= 0) {
          const c = document.createElement('canvas');
          c.width = w; c.height = h;
          c.getContext('2d').putImageData(new ImageData(new Uint8ClampedArray(texels), w, h), 0, 0);
          let fnv = 0x811c9dc5;
          for (let i = 0; i < texels.length; i++) fnv = Math.imul(fnv ^ texels[i], 0x01000193) >>> 0;
          (globalThis.rushTrackTextures ||= []).push({ id, w, h, fnv: fnv.toString(16).padStart(8, '0'), png: c.toDataURL('image/png') });
        }
        return id;
      },
      track: (verts, nverts, batches, nbatches) => {
        if (verts.length > state.trackCap) { if (state.trackV) { M._free(state.trackV); M._free(state.trackB); } state.trackCap = verts.length * 1.5 | 0;
          state.trackV = M._malloc(state.trackCap * 4); state.trackB = M._malloc(state.trackCap * 4); }
        if (batches.length > state.trackCap) return;
        M.HEAPF32.set(verts, state.trackV >> 2);
        new Int32Array(M.HEAPU8.buffer, state.trackB, batches.length).set(batches);
        M._r2web_track(state.trackV, nverts, state.trackB, nbatches);
      },
      trackLights: (records, count) => {
        if (!state.lightRecords) state.lightRecords = M._malloc(256 * 6 * 4);
        M.HEAPF32.set(records.subarray(0, Math.min(count, 256) * 6), state.lightRecords >> 2);
        M._r2web_track_lights(state.lightRecords, Math.min(count, 256));
      },
      passTimes: () => M.UTF8ToString(M._r2web_pass_times()),
      set: (name, value) => M.ccall('r2web_set', 'number', ['string', 'number'], [name, value]),
      debug: (view) => { M._r2web_debug(view); return view; },   // scene.wgsl's debug views (1 albedo, 2 normal, 3 roughness, 4 direct light, 5 indirect, 7 AO, 9 lights per cluster)
    };
    console.log('[render2] ready on ' + (adapter.info ? adapter.info.vendor + ' ' + adapter.info.architecture : 'WebGPU'));
    return true;
  };
})();
