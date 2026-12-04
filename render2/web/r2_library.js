// render2/web/r2_library.js — the browser side of render2's platform (r2_platform.h): fetches and image decoding.
// Images are decoded by the browser (createImageBitmap) and copied into the texture render2 creates for them
// (GPUQueue.copyExternalImageToTexture): no pixels pass through the Wasm heap.
addToLibrary({
  r2js_fetch__deps: ['malloc'],
  r2js_fetch: (pathPtr, done, user) => {
    const path = UTF8ToString(pathPtr);
    fetch(path).then((r) => (r.ok ? r.arrayBuffer() : Promise.reject(new Error(r.status + ' ' + path)))).then((buf) => {
      const bytes = new Uint8Array(buf);
      const ptr = _malloc(Math.max(bytes.length, 1));
      HEAPU8.set(bytes, ptr);
      {{{ makeDynCall('vppp', 'done') }}}(user, ptr, bytes.length);
    }).catch((e) => {
      console.error('[render2] fetch failed: ' + e.message);
      {{{ makeDynCall('vppp', 'done') }}}(user, 0, 0);
    });
  },

  // image fetches: at most 6 at once, each tried 4 times (a burst of hundreds failed with 'Failed to fetch' on a busy machine, and a
  // car whose base texture never came drew white)
  $r2Fetch: { active: 0, queue: [] },
  $r2FetchBlob__deps: ['$r2Fetch'],
  $r2FetchBlob: (path) => new Promise((resolve, reject) => {
    const run = (tries) => {
      r2Fetch.active++;
      fetch(path).then((r) => (r.ok ? r.blob() : Promise.reject(new Error(r.status + ' ' + path))))
        .then((b) => { r2Fetch.active--; next(); resolve(b); })
        .catch((e) => { r2Fetch.active--; next(); if (tries > 1) setTimeout(() => r2Fetch.queue.push(() => run(tries - 1)) && next(), 250); else reject(e); });
    };
    const next = () => { while (r2Fetch.active < 6 && r2Fetch.queue.length) r2Fetch.queue.shift()(); };
    r2Fetch.queue.push(() => run(4));
    next();
  }),
  r2js_image__deps: ['$WebGPU', '$r2FetchBlob'],
  r2js_image: (pathPtr, bytesPtr, length, mimePtr, create, done, user) => {
    const path = pathPtr ? UTF8ToString(pathPtr) : '';
    const source = pathPtr ? r2FetchBlob(path)
                           : Promise.resolve(new Blob([HEAPU8.slice(bytesPtr, bytesPtr + length)], { type: UTF8ToString(mimePtr) || 'image/png' }));
    source.then((blob) => createImageBitmap(blob, { colorSpaceConversion: 'none', premultiplyAlpha: 'none', imageOrientation: 'from-image' }))
      .then((bitmap) => {
        const tex = {{{ makeDynCall('ppii', 'create') }}}(user, bitmap.width, bitmap.height);
        if (!tex) { bitmap.close(); {{{ makeDynCall('vpi', 'done') }}}(user, 0); return; }
        const device = Module['preinitializedWebGPUDevice'];
        device.queue.copyExternalImageToTexture({ source: bitmap }, { texture: WebGPU.getJsObject(tex) }, [bitmap.width, bitmap.height]);
        bitmap.close();
        {{{ makeDynCall('vpi', 'done') }}}(user, 1);
      }).catch((e) => {
        console.error('[render2] image failed: ' + e.message);
        {{{ makeDynCall('vpi', 'done') }}}(user, 0);
      });
  },

  // the page's 2D layer (r2_game.js: the game's WebGL canvas, HUD only) into render2's overlay texture: premultiplied, as displayed
  r2js_copy_overlay__deps: ['$WebGPU'],
  r2js_copy_overlay: (texture, w, h) => {
    const source = Module['r2OverlaySource'];
    if (!source || !texture) return 0;
    const device = Module['preinitializedWebGPUDevice'];
    const cw = Math.min(w, source.width), ch = Math.min(h, source.height);
    device.queue.copyExternalImageToTexture({ source, flipY: false }, { texture: WebGPU.getJsObject(texture), premultipliedAlpha: true }, [cw, ch]);
    return 1;
  },

  r2js_now: () => performance.now(),
});
