// web/shell/shell.js -- the page side of the web host (web/src/web_main.c): instances of the app, the loop, the Gamepad API, audio, the
// Controller Pak's IndexedDB folder, the settings from the URL. Loaded after rush2049.js (createRush, the app built with MODULARIZE; the
// resources bundle's loader runs inside every instance: Emscripten's file packager, cached in IndexedDB with --use-preload-cache).
//
// Settings: the other hosts' environment variables, from the URL query. ?RUSH_VENUE=track1&RUSH_CAR=2 is the developer quick
// start, ?RUSH_SHOT=120:attract.png captures display frame 120 (the PNG is offered for download; window.rushShots lists them),
// ?RUSH_FIXEDSTEP=1 runs one field per display frame, ?RUSH_WINDOW_SIZE=1500x940 sets the drawing size,
// ?RUSH_BOOT_SCRIPT_LINES=300 1000 0 0 6 presses START at field 300 (a pad script, lines separated by ';'). No query: the game's own
// power-on boot.
// The page around the game (loading screen, start gate, settings, controls help, toasts) is web/shell/site.js (window.RushSite).
// Graphics: "Enhanced" (the built-in remaster pack and high quality: the default) or "Original" (no pack, the N64's own view),
// from the settings panel, kept in this browser; ?RUSH_PACK / ?RUSH_HQ override it. ?dev=1 shows the developer controls below.
// The start gate waits for the first key, click or gamepad button once the game is loaded (browsers start audio only after
// one); RushApp.userStarted is a promise of that moment. Automation (navigator.webdriver) passes it at once unless ?RUSH_GATE=1;
// ?RUSH_GATE=0 passes it for everyone.
// Texture pack (developer, ?dev=1): "Choose folder…" takes a folder written by
// tools/remaster/build_pack.sh (its textures/ and models/ folders and the files at its top, such as fonts.json), keeps it in
// IndexedDB and reloads; every instance then gets it at /pack, where the host looks for it (Rush2049-Win/src/util.c).
// ?RUSH_PACK=0 runs without it.
// ?RUSH_ONLINE_LOBBY=http://localhost:8787 plays online: the page loads online-page.js (web/online/src/browser/online-page.ts), which
// runs the ONLINE screens on that lobby in one instance and each match in a second one (window.RushApp below).
// ?RUSH_LEADERBOARD=http://localhost:8787 is the leaderboards: solo runs posted to that lobby's boards, and ghosts to race
// (online-page.js, web/online/src/browser/leaderboard-page.ts).
'use strict';

(function () {
  const statusLine = document.getElementById('status');
  const firstCanvas = document.getElementById('canvas');
  const query = new URLSearchParams(location.search);
  // a deployment's defaults (online/scripts/stage_public.sh writes window.RUSH_SITE_DEFAULTS into its page), then the URL's
  const settings = Object.assign({}, window.RUSH_SITE_DEFAULTS || {});
  for (const [k, v] of query) if (/^RUSH_[A-Z0-9_]+$/.test(k)) settings[k] = v;

  const site = window.RushSite;
  const dev = site.dev;
  function status(text) {
    statusLine.textContent = text;
    // the online page's failure (web/online/src/browser/online-page.ts fail()) reaches the page through its status line
    if (window.rushOnline && window.rushOnline.phase === 'error' && !failed) {
      failed = true;
      site.fatal('Something went wrong', 'The game stopped. Reload the page to play again.');
    }
  }
  let failed = false;
  function fail(e) {
    console.error(e);
    status('failed: ' + e);
    if (failed) return;
    failed = true;
    site.fatal('The game could not start', webgl2Missing() ? 'This browser has no WebGL 2. Use a recent Chrome, Edge, Firefox or Safari.'
                                                           : 'Check your connection and reload the page.');
  }
  function webgl2Missing() {
    try { return !document.createElement('canvas').getContext('webgl2'); } catch (e) { return true; }
  }

  // ---- graphics: "enhanced" (the built-in pack, high quality) or "original" (no pack, no high quality), kept in this browser.
  // The URL's RUSH_PACK / RUSH_HQ win; developer pages (?dev=1) keep the old controls and their own choice instead.
  const GRAPHICS_KEY = 'rush2049-graphics';
  /** Enhanced picked in the settings (not just the default): high quality stays on whatever the frame governor measures. */
  function explicitEnhanced() {
    if (dev) return false;
    try { return localStorage.getItem(GRAPHICS_KEY) === 'enhanced'; } catch (e) { return false; }
  }
  function storedGraphics() {
    try { return localStorage.getItem(GRAPHICS_KEY) === 'original' ? 'original' : 'enhanced'; } catch (e) { return 'enhanced'; }
  }
  const pageGraphics = storedGraphics();
  if (!dev && pageGraphics === 'original') {
    if (!query.has('RUSH_PACK')) settings.RUSH_PACK = '0';
    if (!query.has('RUSH_HQ')) settings.RUSH_HQ = '0';
  }
  site.setGraphics({
    get: storedGraphics,
    set(value) {   // true: the change needs a restart (the pack is installed when an instance starts)
      try { localStorage.setItem(GRAPHICS_KEY, value); } catch (e) { /* no storage */ }
      if (value !== 'enhanced') return value !== pageGraphics;
      // Enhanced picked: the player's choice wins over the frame governor's, kept or measured
      const reduced = governor.hqOff;
      try { localStorage.removeItem(GOVERNOR_KEY); } catch (e) { /* no storage */ }
      governor.storedLow = false;
      governor.benchSlow = false;
      if (governor.level > 0) { governor.level = 0; sizeCanvas(firstCanvas); }
      return value !== pageGraphics || reduced;
    },
    /** What the page runs now, when it is not what the setting says: high quality off by the frame governor. */
    reduced: () => (!dev && storedGraphics() === 'enhanced' && governor.hqOff ? (governor.benchSlow && governor.level < GOVERNOR_HQ_OFF ? 'bench' : 'frames') : null),
  });

  // ---- invites. A link opened as the page (?invite=<code> or #invite=<code>): the code goes to the lobby, which sets its
  // HttpOnly session cookie (online/lib/server/invites.ts), and leaves the address bar at once. The lobby's own /i/<code> needs no
  // script: it redirects here, with ?invite_status=<reason> when the link did not work. The lobby is the page's own origin unless
  // RUSH_ONLINE_LOBBY / RUSH_LEADERBOARD name another. The page then asks the lobby whether this browser holds an invite
  // (GET /api/invite) and says so: unlocked (the first time it sees one), or needed.
  const INVITED_KEY = 'rush2049-invited';
  const INVITE_FAILURES = {
    invite_invalid: ['This invite link does not work', 'Check the link, or ask for a new one.'],
    invite_expired: ['This invite has expired', 'Ask for a new invite link.'],
    invite_revoked: ['This invite was withdrawn', 'Ask for a new invite link.'],
    invite_used_up: ['This invite has been used up', 'Ask for a new invite link.'],
    rate_limited: ['Too many tries', 'Try the link again in a few minutes.'],
  };
  function inviteFailed(reason) {
    const [title, text] = INVITE_FAILURES[reason] || INVITE_FAILURES.invite_invalid;
    site.toast('error', title, text, 9000);
  }
  function inviteUnlocked() {
    site.toast('success', "You're in", 'Online play unlocked.', 8000);
    try { localStorage.setItem(INVITED_KEY, '1'); } catch (e) { /* no storage */ }
  }
  function takeInvite() {
    const hash = new URLSearchParams(location.hash.slice(1));
    const code = query.get('invite') || hash.get('invite');
    const failure = query.get('invite_status');
    if (code || failure || hash.has('invite')) {
      const clean = new URL(location.href);
      clean.searchParams.delete('invite');
      clean.searchParams.delete('invite_status');
      if (hash.has('invite')) clean.hash = '';
      history.replaceState(null, '', clean.href);
    }
    const lobbySetting = settings.RUSH_ONLINE_LOBBY || settings.RUSH_LEADERBOARD;
    const lobby = (lobbySetting || location.origin).replace(/\/+$/, '');
    let told = false;
    const redeemed = !code ? Promise.resolve() : fetch(lobby + '/api/invite', {
      method: 'POST', credentials: 'include', referrerPolicy: 'no-referrer',
      headers: { 'content-type': 'application/json' }, body: JSON.stringify({ code }),
    }).then((r) => {
      told = true;
      if (r.ok) { status('invite accepted: online play is open'); inviteUnlocked(); return; }
      status('that invite link does not work');
      return r.json().catch(() => ({})).then((j) => inviteFailed(r.status === 429 ? 'rate_limited' : j.error));
    }).catch(() => {
      told = true;
      site.toast('error', 'The lobby cannot be reached', 'Your invite could not be checked. Try the link again later.', 9000);
    });
    if (failure) { told = true; inviteFailed(failure); }
    // whether this browser holds an invite: only where there is a lobby (the deployment's page, or an online / leaderboards URL)
    if (!lobbySetting) return redeemed;
    redeemed.then(() => fetch(lobby + '/api/invite', { credentials: 'include' }))
      .then((r) => (r && r.ok ? r.json() : null)).catch(() => null)
      .then((j) => {
        if (!j || told) return;
        let seen = null;
        try { seen = localStorage.getItem(INVITED_KEY); } catch (e) { /* no storage */ }
        if (j.invited && seen !== '1') inviteUnlocked();
        else if (j.required && !j.invited) {   // said once per tab
          let said = null;
          try { localStorage.removeItem(INVITED_KEY); said = sessionStorage.getItem(INVITED_KEY); sessionStorage.setItem(INVITED_KEY, 'needed'); } catch (e) { /* no storage */ }
          if (!said) site.toast('info', 'Online play is invite-only', 'Open your invite link to race online. Everything else is open.', 9000);
        }
      });
    return redeemed;
  }

  // ---- the pack: files kept in their own IndexedDB database, written into each instance's file system before main()
  // Keys are paths relative to the pack's folder: textures/<KEY>.png, textures/aliases.json, models/<OBJ>.glb with the images
  // the models name (models/textures/...), models/body_smoothing.json, and files at the pack's top (fonts.json). Version 1 of the
  // database kept only textures/, by bare name: the upgrade moves those under textures/.
  const PACK_DB = 'rush2049-texture-pack', PACK_STORE = 'files', PACK_DB_VERSION = 2;
  function packDb() {
    return new Promise((resolve, reject) => {
      const req = indexedDB.open(PACK_DB, PACK_DB_VERSION);
      req.onupgradeneeded = (ev) => {
        if (ev.oldVersion < 1) { req.result.createObjectStore(PACK_STORE); return; }
        if (ev.oldVersion < 2) {
          const store = req.transaction.objectStore(PACK_STORE);
          const cursor = store.openCursor();
          cursor.onsuccess = () => {
            const c = cursor.result;
            if (!c) return;
            if (!String(c.key).includes('/')) { store.put(c.value, 'textures/' + c.key); c.delete(); }
            c.continue();
          };
        }
      };
      req.onsuccess = () => resolve(req.result);
      req.onerror = () => reject(req.error);
    });
  }
  function packTransaction(mode, work) {
    return packDb().then((db) => new Promise((resolve, reject) => {
      const tx = db.transaction(PACK_STORE, mode);
      work(tx.objectStore(PACK_STORE));
      tx.oncomplete = () => { db.close(); resolve(); };
      tx.onerror = () => { db.close(); reject(tx.error); };
    }));
  }
  // {path: Uint8Array} of the stored pack (paths relative to the pack's folder), or null
  function loadTexturePack() {
    if (settings.RUSH_PACK === '0' || !window.indexedDB) return Promise.resolve(null);
    return packDb().then((db) => new Promise((resolve) => {
      const files = {};
      const cursor = db.transaction(PACK_STORE, 'readonly').objectStore(PACK_STORE).openCursor();
      cursor.onsuccess = () => {
        const c = cursor.result;
        if (c) { files[c.key] = new Uint8Array(c.value); c.continue(); return; }
        db.close();
        resolve(Object.keys(files).length ? files : null);
      };
      cursor.onerror = () => { db.close(); resolve(null); };
    })).catch(() => null);
  }
  // A chosen folder's file -> its path in the pack, or null: from its textures/ or models/ folder on (the pack's folder, or the
  // folder above it, may be the one chosen), or a file at the top of the chosen folder (fonts.json).
  function packPath(relative) {
    const parts = relative.split('/').filter(Boolean);
    const at = parts.findIndex((p) => p === 'textures' || p === 'models');
    if (at >= 0 && at < parts.length - 1) return parts.slice(at).join('/');
    if (parts.length === 2 && /\.(json|txt)$/i.test(parts[1])) return parts[1];
    return null;
  }
  function storeTexturePack(fileList) {
    const picked = [];
    for (const f of fileList) {
      const name = packPath(f.webkitRelativePath || f.name);
      if (name) picked.push([name, f]);
    }
    if (!picked.some(([name]) => /^(textures|models)\//.test(name))) return Promise.reject(new Error('no textures/ or models/ folder in it'));
    return Promise.all(picked.map(([name, f]) => f.arrayBuffer().then((b) => [name, b]))).then((entries) =>
      packTransaction('readwrite', (store) => { store.clear(); for (const [name, b] of entries) store.put(b, name); }));
  }
  function removeTexturePack() { return packTransaction('readwrite', (store) => store.clear()); }
  let texturePack = null;
  function texturePackControls() {
    const state = document.getElementById('texture-pack-state');
    const choose = document.getElementById('texture-pack-choose');
    const remove = document.getElementById('texture-pack-remove');
    const input = document.getElementById('texture-pack-input');
    if (!state) return;
    const names = texturePack ? Object.keys(texturePack) : [];
    const textures = names.filter((k) => /^textures\/[^/]+\.png$/i.test(k)).length;
    const models = names.filter((k) => /^models\/[^/]+\.glb$/i.test(k)).length;
    const parts = [];
    if (textures) parts.push(textures + ' textures');
    if (models) parts.push(models + ' models');
    state.textContent = settings.RUSH_PACK === '0' ? 'Texture pack: off'
      : names.length ? 'Texture pack: ' + (parts.join(', ') || names.length + ' files')
      : bundledPack ? 'Texture pack: built in (' + bundledPack.textures + ' textures, ' + bundledPack.models + ' models)'
      : 'Texture pack: none';
    remove.hidden = !names.length;
    choose.onclick = () => input.click();
    input.onchange = () => storeTexturePack(input.files).then(() => location.reload(),
      (e) => { state.textContent = 'Texture pack: ' + e.message; });
    remove.onclick = () => removeTexturePack().then(() => location.reload());
  }
  // The pack this build carries (Rush2049-Mac/Resources/pack, bundled as rush2049_pack.data at /res/pack; build/pack.json says so):
  // used when no pack was chosen. ?RUSH_PACK=0 turns both off, through the file system (/pack/off), never the environment of the
  // match instance, which an online match hashes.
  let bundledPack = null;
  function loadBundledPack() {
    return fetch('pack.json', { cache: 'no-cache' }).then((r) => (r.ok ? r.json() : null)).catch(() => null)
      .then((j) => { bundledPack = j && j.bundled ? j : null; });
  }
  function packOn() { return settings.RUSH_PACK !== '0' && !!(texturePack || bundledPack); }
  function installTexturePack(m) {
    if (settings.RUSH_PACK === '0') {   /* no pack at all: Rush2049-Win/src/util.c remaster_pack_dir skips /res/pack too */
      try { m.FS.mkdir('/pack'); } catch (e) { /* exists */ }
      m.FS.writeFile('/pack/off', '');
      return;
    }
    if (!texturePack) return;
    const made = new Set();
    const folder = (path) => {
      if (made.has(path)) return;
      const parent = path.slice(0, path.lastIndexOf('/'));
      if (parent && parent !== '/pack' && parent.startsWith('/pack')) folder(parent);
      if (path !== '/') try { m.FS.mkdir(path); } catch (e) { /* exists */ }
      made.add(path);
    };
    folder('/pack');
    for (const name in texturePack) {
      const path = '/pack/' + name;
      folder(path.slice(0, path.lastIndexOf('/')));
      m.FS.writeFile(path, texturePack[name]);
    }
    // no environment variable: the host looks in /pack by itself (Rush2049-Win/src/util.c remaster_pack_dir); the environment is in
    // the instance's memory, which an online match hashes, so it stays the same with or without a pack
  }

  // ---- High quality (view only: 4x MSAA, mip chains with trilinear + anisotropic filtering, longer view-side LOD and draw
  // distances; Rush2049-Win/src/hle.h). The choice is kept in this browser (localStorage) and handed to each instance through
  // web_set_high_quality, never through the environment, which an online match hashes: peers may choose differently.
  // ?RUSH_HQ=1 / 0 overrides it for this page. Unset: on when a texture pack is in use (a chosen one, or the built-in one).
  // The checkbox and its kept choice are developer controls (?dev=1); otherwise the graphics setting above decides.
  const HQ_KEY = 'rush2049-high-quality';
  // ---- the frame governor: the default look scales to the device. A display frame's work (the game's step and draw in JavaScript and
  // Wasm: its frame cost) is measured; when, over GOVERNOR_SUSTAINED_WINDOWS windows of GOVERNOR_WINDOW_MS in a row (after the first
  // GOVERNOR_WARMUP_MS), the work p75 is over GOVERNOR_WORK_MS of the game's 16.7 ms frame, the look steps down: first the drawing at
  // one pixel per CSS pixel (no 2x density), then high quality off (no MSAA, no SSR / TAA / motion blur / shadows: the original look,
  // at 640x480). Only a sustained frame cost counts, never a one-off: a hidden tab's frames (throttled or none) and a gap over
  // GOVERNOR_GAP_MS (a load, a stall, a busy machine) restart the measuring with a new warm-up; the frame interval alone (a display or
  // an energy saver capping frames at 30 Hz) is not a slow device. Only the default steps down: high quality chosen by hand (?RUSH_HQ=1,
  // the dev checkbox, or Enhanced picked in the settings) stays; ?RUSH_AUTO_QUALITY=0 turns the governor off. The density changes at
  // once; high quality off applies to the next instance the page makes (the next online race, the next visit), never to a game
  // running: a running instance that changed its view detail mid-race left racing cars' bodies undrawn (online_e2e car body check).
  // High quality off is kept in this browser for GOVERNOR_KEEP_MS, then a later visit tries high quality again. A kept record of
  // another release (GOVERNOR_STORE_VERSION) is dropped: the older rules turned high quality off after one slow stretch, for good.
  // window.rushGovernor says what it measured and did.
  const GOVERNOR_WARMUP_MS = 4000, GOVERNOR_WINDOW_MS = 2500, GOVERNOR_SUSTAINED_WINDOWS = 4, GOVERNOR_GAP_MS = 250;
  const GOVERNOR_DENSITY_1X = 1, GOVERNOR_HQ_OFF = 2;
  const GOVERNOR_WORK_MS = 14;
  const GOVERNOR_KEY = 'rush2049-auto-quality';
  const GOVERNOR_STORE_VERSION = 2;
  const GOVERNOR_KEEP_MS = 24 * 3600 * 1000;
  // level: what this page measured; storedLow: high quality off kept from an earlier visit; benchSlow: the last CPU bench before an online
  // match found a slow device (that match only); hqOff: whether the newest instance was made with high quality off by the governor
  const governor = { level: 0, since: 0, work: [], intervals: [], behindWindows: 0, steps: [], storedLow: false, benchSlow: false, hqOff: false,
                     dropped: null };
  function readStoredLow() {
    let raw = null;
    try { raw = localStorage.getItem(GOVERNOR_KEY); } catch (e) { return false; }
    if (raw === null) return false;
    let rec = null;
    try { rec = JSON.parse(raw); } catch (e) { /* the older releases' plain 'low' */ }
    const fresh = rec && rec.v === GOVERNOR_STORE_VERSION && typeof rec.at === 'number' && Date.now() - rec.at >= 0 && Date.now() - rec.at < GOVERNOR_KEEP_MS;
    if (!fresh) {
      governor.dropped = raw;
      try { localStorage.removeItem(GOVERNOR_KEY); } catch (e) { /* no storage */ }
      console.log(`[quality] the kept "high quality off" (${raw}) is dropped: ${rec && rec.v === GOVERNOR_STORE_VERSION ? 'older than a day' : 'an older release\'s'}; high quality is tried again`);
      return false;
    }
    return true;
  }
  function storeLow(why) {
    try { localStorage.setItem(GOVERNOR_KEY, JSON.stringify({ v: GOVERNOR_STORE_VERSION, at: Date.now(), why })); } catch (e) { /* this page only */ }
  }
  governor.storedLow = readStoredLow() && settings.RUSH_AUTO_QUALITY !== '0';
  if (governor.storedLow) governor.level = GOVERNOR_HQ_OFF;
  /** The governor turns the default high quality off (kept, measured on this page, or the last match's CPU bench). */
  function autoLow() {
    return settings.RUSH_AUTO_QUALITY !== '0' && !explicitEnhanced() && (governor.level >= GOVERNOR_HQ_OFF || governor.benchSlow);
  }
  governor.hqOff = autoLow();
  governor.highQuality = () => highQualityOn();   // what the next instance gets (tests)
  window.rushGovernor = governor;
  function quantile(xs, q) { const a = xs.slice().sort((x, y) => x - y); return a.length ? a[Math.min(a.length - 1, Math.floor(q * a.length))] : 0; }
  /** The measuring starts over: a new warm-up, no window, no run of slow windows. */
  function governorRestart(now) {
    governor.since = now;
    governor.work = [];
    governor.intervals = [];
    governor.behindWindows = 0;
  }
  // a hidden tab gets throttled frames or none: what it measures is not the device's
  document.addEventListener('visibilitychange', () => governorRestart(0));
  /** One display frame of the instance on screen: its work (ms) and its interval since the previous one (ms). */
  function frameGovernor(workMs, intervalMs) {
    if (settings.RUSH_AUTO_QUALITY === '0' || governor.level >= GOVERNOR_HQ_OFF) return;
    const now = performance.now();
    if (document.visibilityState !== 'visible' || intervalMs > GOVERNOR_GAP_MS) { governorRestart(now); return; }
    if (!governor.since) governor.since = now;
    if (now - governor.since < GOVERNOR_WARMUP_MS || !(intervalMs > 0)) return;
    governor.work.push(workMs);
    governor.intervals.push(intervalMs);
    if (now - governor.since < GOVERNOR_WARMUP_MS + GOVERNOR_WINDOW_MS) return;
    const work75 = quantile(governor.work, 0.75), interval75 = quantile(governor.intervals, 0.75);
    governor.work = [];
    governor.intervals = [];
    governor.since = now - GOVERNOR_WARMUP_MS;   // the next window starts now
    governor.behindWindows = work75 > GOVERNOR_WORK_MS ? governor.behindWindows + 1 : 0;
    if (governor.behindWindows < GOVERNOR_SUSTAINED_WINDOWS) return;
    governor.behindWindows = 0;
    if (!highQualityOn() || highQualityChoice() === 1) return;
    governor.level = (window.devicePixelRatio || 1) > 1 && governor.level < GOVERNOR_DENSITY_1X ? GOVERNOR_DENSITY_1X : GOVERNOR_HQ_OFF;
    governor.steps.push({ atMs: Math.round(now), level: governor.level, work75, interval75 });
    const why = `frame work p75 ${work75.toFixed(1)} ms for ${GOVERNOR_SUSTAINED_WINDOWS * GOVERNOR_WINDOW_MS / 1000} s`;
    console.log(`[quality] ${why}: ` + (governor.level === GOVERNOR_HQ_OFF ? 'high quality off from the next game' : 'drawing at 1x density'));
    if (governor.level === GOVERNOR_HQ_OFF) {
      storeLow(why);
      // the sound steps down at once (view only, no state of the game's): the live instances' resampler to the cubic
      for (const m of liveInstances) applyAudioInterp(m);
    } else sizeCanvas(firstCanvas);
  }
  /**
   * The online page's CPU bench before a match (a slow device: the default look with high quality off for that match's instance, which
   * is made next, and the cubic resampler; `module`, if given, at once). For that match only, never kept: the next match benches again.
   * A high quality chosen by hand stays; ?RUSH_AUTO_QUALITY=0 leaves everything as it is.
   */
  function governorBench(slow, why, module) {
    if (settings.RUSH_AUTO_QUALITY === '0') return;
    if (slow !== governor.benchSlow) {
      governor.steps.push({ atMs: Math.round(performance.now()), bench: slow, why });
      console.log(`[quality] CPU bench (${why}): ` + (slow ? 'a slow device, high quality off for this match' : 'fast enough for high quality'));
    }
    governor.benchSlow = slow;
    governor.hqOff = autoLow();
    if (module) applyAudioInterp(module);
  }
  /** The sound's resampler of an instance: the windowed sinc, or the cubic once the governor stepped high quality off (?RUSH_AUDIO_SINC=1
   *  keeps the sinc). */
  function applyAudioInterp(module) {
    if (module && module._web_set_audio_interp) module._web_set_audio_interp(audioSinc() ? 1 : 0);
  }
  /** Whether the sound's resampler is the windowed sinc (else the cubic, once the governor stepped high quality off). */
  function audioSinc() {
    return !(autoLow() && settings.RUSH_AUDIO_SINC !== '1');
  }
  const liveInstances = new Set();
  function highQualityChoice() {
    if (settings.RUSH_HQ === '1' || settings.RUSH_HQ === '0') return Number(settings.RUSH_HQ);
    if (dev) try { const v = localStorage.getItem(HQ_KEY); if (v === '1' || v === '0') return Number(v); } catch (e) { /* no storage */ }
    if (explicitEnhanced()) return 1;   // Enhanced picked in the settings: the player's choice, which the governor never overrides
    if (governor.hqOff) return 0;   // the frame governor turned the default high quality off on this device
    return -1;
  }
  function applyHighQuality(module) {
    if (module && module._web_set_high_quality) module._web_set_high_quality(highQualityChoice());
  }
  function highQualityControl() {
    const box = document.getElementById('high-quality');
    if (!box) return;
    const choice = highQualityChoice();
    box.checked = choice >= 0 ? choice === 1 : packOn();
    box.onchange = () => {
      try { localStorage.setItem(HQ_KEY, box.checked ? '1' : '0'); } catch (e) { /* no storage: this page only */ }
      settings.RUSH_HQ = box.checked ? '1' : '0';
      for (const m of liveInstances) applyHighQuality(m);
      sizeCanvas(firstCanvas);
    };
  }

  // ---- Show player names (view only: the other players' names over their cars in an online match, game/render/name_tags.h). On
  // unless turned off; kept in this browser and handed to each instance through web_name_tags_set, at once (no restart), never through
  // the environment, which an online match hashes.
  const NAMES_KEY = 'rush2049-player-names';
  function playerNamesOn() {
    try { return localStorage.getItem(NAMES_KEY) !== 'off'; } catch (e) { return true; }
  }
  function applyPlayerNames(module) {
    if (module && module._web_name_tags_set) module._web_name_tags_set(playerNamesOn() ? 1 : 0);
  }
  site.setPlayerNames({
    get: () => (playerNamesOn() ? 'on' : 'off'),
    set(value) {
      try { localStorage.setItem(NAMES_KEY, value === 'off' ? 'off' : 'on'); } catch (e) { /* no storage: this page only */ }
      for (const m of liveInstances) applyPlayerNames(m);
    },
  });

  // RUSH_WINDOW_SIZE=WxH: the drawing size (default 640x480; the Mac app's window size makes captures comparable pixel for pixel).
  // With high quality and no RUSH_WINDOW_SIZE the canvas follows the window's shape instead (widescreen: the renderer widens the 3D
  // and lays the race HUD out to the edges) at the display's pixel density (at most 2). The page shows the canvas full-bleed
  // (site.css: object-fit contain, so a 4:3 drawing is pillarboxed).
  const size = /^(\d+)x(\d+)$/.exec(settings.RUSH_WINDOW_SIZE || '');
  function highQualityOn() { const c = highQualityChoice(); return c >= 0 ? c === 1 : packOn(); }
  function sizeCanvas(canvas) {
    if (size) {
      canvas.width = Number(size[1]); canvas.height = Number(size[2]);
      canvas.style.aspectRatio = size[1] + ' / ' + size[2];
      return;
    }
    if (canvas !== firstCanvas) return;
    if (!highQualityOn()) {
      canvas.width = 640; canvas.height = 480;
      canvas.style.aspectRatio = '4 / 3';
      return;
    }
    const w = Math.max(1, window.innerWidth), h = Math.max(1, window.innerHeight);
    const dpr = governor.level >= GOVERNOR_DENSITY_1X ? 1 : Math.min(window.devicePixelRatio || 1, 2);
    canvas.width = Math.round(w * dpr); canvas.height = Math.round(h * dpr);
    canvas.style.aspectRatio = w + ' / ' + h;
  }
  sizeCanvas(firstCanvas);
  window.addEventListener('resize', () => sizeCanvas(firstCanvas));

  // ---- the Gamepad API, "standard" mapping -> HostGamepad (Rush2049-Win/src/game.h HOST_PAD_* bit order)
  // standard indices: 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 LT, 7 RT, 9 Start, 12-15 D-pad up / down / left / right; axes 0-3 LX LY RX RY (down +)
  const STANDARD_TO_HOST = [[0, 0], [1, 1], [2, 2], [3, 3], [4, 4], [5, 5], [9, 6], [12, 7], [13, 8], [14, 9], [15, 10]];
  let gamepadIndex = -1;
  function firstStandardPad() {
    const pads = navigator.getGamepads ? navigator.getGamepads() : [];
    for (const p of pads) if (p && p.connected && p.mapping === 'standard') return p;
    return null;
  }
  function pollGamepad(module) {
    const p = firstStandardPad();
    if (!p) { if (gamepadIndex >= 0) { gamepadIndex = -1; module._web_set_gamepad(0, 0, 0, 0, 0, 0, 0, 0); } return; }
    if (p.index !== gamepadIndex) { gamepadIndex = p.index; console.log('[input] gamepad connected: ' + p.id); }
    let bits = 0;
    for (const [standard, host] of STANDARD_TO_HOST) if (p.buttons[standard] && p.buttons[standard].pressed) bits |= 1 << host;
    if (bits && !audioRunning()) audioUnlock();   // a pad press: the browsers that count it as a gesture start the sound
    const axis = (i) => (p.axes[i] || 0);
    const trigger = (i) => (p.buttons[i] ? p.buttons[i].value : 0);
    module._web_set_gamepad(1, bits >>> 0, axis(0), -axis(1), axis(2), -axis(3), trigger(6), trigger(7));
  }
  function rumble(on) {
    const p = firstStandardPad();
    const act = p && p.vibrationActuator;
    if (!act) return;
    if (on) act.playEffect('dual-rumble', { duration: 1000, strongMagnitude: 0.75, weakMagnitude: 0.75 }).catch(() => {});
    else if (act.reset) act.reset().catch(() => {});
  }

  // ---- audio: one AudioWorklet for the page, fed after every frame from the mixer ring (gcb_audio_render) of the instance on screen.
  // RUSH_AUDIO_CAPTURE=1 (tests): no AudioContext; the samples are pulled at 48 kHz all the same and hashed (window.rushAudio).
  // Browsers let an AudioContext run only after a user gesture: one made before it stays suspended, and its resume() outside a gesture
  // is not refused but left pending. So the context is made (and its worklet loaded) whenever the page first asks, and every key,
  // pointer or gamepad press until it runs calls resume() inside that gesture (audioUnlock). Until it runs, the mixer ring is drained
  // and its samples dropped: the worklet's queue then starts empty, with no backlog of stale sound behind it.
  const audio = { ctx: null, node: null, module: null, workerFeed: null, capture: settings.RUSH_AUDIO_CAPTURE === '1' };
  const AUDIO_PULL_FRAMES = 2048;   // web_main.c WEB_AUDIO_FRAMES
  window.rushAudio = { frames: 0, hash: 2166136261 };
  // the worklet's reports (every 250 ms): queue now and its peak since the last report (ms), trims, underruns, the context's latencies;
  // queuedHistogram: the reports by peak queue, in 25 ms bins (the last bin: 250 ms and more)
  window.rushAudioStats = { reports: 0, queuedMs: 0, queuedMaxMs: 0, peakQueuedMs: 0, trims: 0, trimmedMs: 0, underruns: 0,
                            queuedHistogram: new Array(11).fill(0) };
  function audioRunning() { return audio.capture || (!!audio.node && audio.ctx.state === 'running'); }
  function audioContextStart() {
    if (audio.ctx || audio.capture || settings.RUSH_AUDIO === '0' || !window.AudioContext) return Promise.resolve();
    let ctx;
    try {
      ctx = new AudioContext({ sampleRate: 48000, latencyHint: 'interactive' });
    } catch (e) {
      ctx = new AudioContext({ latencyHint: 'interactive' });   // a browser that will not resample to 48 kHz: the mixer runs at its rate
    }
    audio.ctx = ctx;
    ctx.onstatechange = () => console.log('[audio] ' + ctx.state);
    audioResume();
    return ctx.audioWorklet.addModule('audio-worklet.js').then(() => {
      const node = new AudioWorkletNode(ctx, 'rush-mixer-output', { numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2],
                                                                         processorOptions: { trim: settings.RUSH_AUDIO_TRIM !== '0' } });
      node.connect(ctx.destination);
      // the worklet's queue (audio-worklet.js STATS_EVERY): how far the sound plays behind the game, for the net stats overlay and tests
      node.port.onmessage = (e) => {
        const s = e.data, ms = (frames) => Math.round((1000 * frames) / s.sampleRate), st = window.rushAudioStats;
        Object.assign(st, {
          queuedMs: ms(s.queued), queuedMaxMs: ms(s.queuedMax), trims: s.trims, trimmedMs: ms(s.trimmedFrames), underruns: s.underruns,
          overflowMs: ms(s.overflowFrames), primeMs: ms(s.prime), sampleRate: s.sampleRate,
          baseLatencyMs: Math.round(1000 * (ctx.baseLatency || 0)), outputLatencyMs: Math.round(1000 * (ctx.outputLatency || 0)),
          reports: st.reports + 1,
        });
        st.peakQueuedMs = Math.max(st.peakQueuedMs, st.queuedMaxMs);
        st.queuedHistogram[Math.min(st.queuedHistogram.length - 1, Math.floor(st.queuedMaxMs / 25))]++;
      };
      audio.node = node;
      if (audio.module) audioAttach(audio.module);
      if (audio.workerFeed) giveWorkerFeed();
    }).catch((e) => console.warn('[audio] unavailable: ' + e));
  }
  function audioResume() {
    if (audio.ctx && audio.ctx.state === 'suspended') audio.ctx.resume().catch((e) => console.warn('[audio] resume: ' + e));
  }
  // a user gesture: make the context if there is none yet, and resume it in the gesture
  function audioUnlock() {
    if (!audio.ctx) audioContextStart();
    else audioResume();
  }
  // the instance whose sound plays (the screens, then the match, then the screens again)
  function audioAttach(module) {
    audio.module = module;
    if (!module || module.rushAudioStarted) return;
    if (audio.capture) { module._web_audio_start(48000); module.rushAudioStarted = true; }
    else if (audio.node) { module._web_audio_start(audio.ctx.sampleRate); module.rushAudioStarted = true; }
    if (module.rushAudioStarted) applyAudioInterp(module);   // the start sets the mixer up with the sinc
  }
  /**
   * An instance in a Worker (the online match's simulation, web/online sim-worker.ts) runs the mixer there and feeds the worklet itself:
   * `ready(port, rate, sinc)` gets a port of its own to the worklet once the sound runs (now, or after the gesture that starts it); the
   * page pumps no instance meanwhile.
   */
  function audioWorkerFeed(ready) {
    audio.module = null;
    audio.workerFeed = ready;
    if (audio.node) giveWorkerFeed();
  }
  function giveWorkerFeed() {
    const ready = audio.workerFeed;
    audio.workerFeed = null;
    const channel = new MessageChannel();
    audio.node.port.postMessage({ feed: channel.port2 }, [channel.port2]);
    ready(channel.port1, audio.ctx.sampleRate, audioSinc());
  }
  function audioPump(module) {
    if (module !== audio.module || !module.rushAudioStarted) return;
    const play = audioRunning();
    const base = module._web_audio_buffer_address() >>> 2;
    let avail = module._web_audio_buffered();
    while (avail > 0) {
      const n = module._web_audio_pull(Math.min(avail, AUDIO_PULL_FRAMES));
      if (n <= 0) break;
      avail -= n;
      if (!play) continue;   // suspended (no gesture yet): drained, not queued
      const samples = module.HEAPF32.slice(base, base + 2 * n);
      if (audio.capture) {
        const bytes = new Uint8Array(samples.buffer);
        let h = window.rushAudio.hash;
        for (let i = 0; i < bytes.length; i++) h = Math.imul(h ^ bytes[i], 16777619) >>> 0;
        window.rushAudio.hash = h;
        window.rushAudio.frames += n;
      } else {
        audio.node.port.postMessage(samples, [samples.buffer]);
      }
    }
  }
  // the gestures a browser lets audio start in (captured on the window, before the game's own key handlers see them)
  for (const ev of ['keydown', 'pointerdown', 'pointerup', 'touchend']) {
    window.addEventListener(ev, () => { if (!audioRunning()) audioUnlock(); }, { capture: true });
  }

  // ---- captures (RUSH_SHOT): web_main.c writes /shots/<name> in the instance's file system
  window.rushShots = [];
  function saveShot(module, label, path, frame, field) {
    const bytes = module.FS.readFile(path);
    const name = path.split('/').pop();
    window.rushShots.push({ name, frame, field, png: bytes, instance: label });
    if (!navigator.webdriver && name.endsWith('.png')) {
      const a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([bytes], { type: 'image/png' }));
      a.download = name;
      a.click();
    }
  }

  // ---- loading: the module's code fetched once by the page (its progress counts on the loading screen) and compiled once for
  // every instance (the screens, each match); the resources bundles report their download through setStatus (Emscripten's file
  // packager: "Downloading data... (loaded/total)", both bundles summed).
  const download = { wasmLoaded: 0, wasmTotal: 0, dataLoaded: 0, dataTotal: 0 };
  const DATA_BYTES_GUESS = 50e6;   // until the bundles say their size: rush2049.data and the pack, about 50 MB
  function showProgress() {
    const total = (download.wasmTotal || 5e6) + (download.dataTotal || DATA_BYTES_GUESS);
    site.progress(download.wasmLoaded + download.dataLoaded, total);
  }
  function moduleStatus(text, module) {
    const m = /\((\d+)\/(\d+)\)/.exec(text);
    if (m && !gatePassed) {
      // the sum covers the bundles that have started: one not started yet counts at the pack's size (pack.json) or a guess
      const notStarted = Math.max(0, (module.expectedDataFileDownloads || 0) - Object.keys(module.dataFileDownloads || {}).length);
      download.dataLoaded = Number(m[1]);
      download.dataTotal = Math.max(download.dataTotal, Number(m[2]) + notStarted * ((bundledPack && bundledPack.bytes) || 25e6));
      showProgress();
    }
    if (!gatePassed && /^Running/.test(text)) site.step('Starting');
  }
  function fetchWasm() {
    return fetch('rush2049.wasm').then((r) => {
      if (!r.ok) throw new Error('rush2049.wasm: ' + r.status);
      download.wasmTotal = Number(r.headers.get('content-length')) || 0;
      if (!r.body || !download.wasmTotal) return r.arrayBuffer();
      const reader = r.body.getReader(), chunks = [];
      const pump = () => reader.read().then(({ done, value }) => {
        if (done) return new Blob(chunks).arrayBuffer();
        chunks.push(value);
        download.wasmLoaded += value.length;
        showProgress();
        return pump();
      });
      return pump();
    }).then((bytes) => { download.wasmLoaded = download.wasmTotal = bytes.byteLength; showProgress(); return WebAssembly.compile(bytes); });
  }
  let compiledWasm = null;
  function instantiateWasm(imports, receive) {
    compiledWasm = compiledWasm || fetchWasm();
    compiledWasm.then((module) => WebAssembly.instantiate(module, imports), (e) => {
      console.warn('[load] ' + e + ': the module fetches its code itself');
      compiledWasm = null;
      return WebAssembly.instantiateStreaming(fetch('rush2049.wasm'), imports).then((r) => r.instance);
    }).then((instance) => receive(instance), fail);
    return {};
  }

  // ---- the start gate (site.js): after the first instance is ready, before its first frame. RushApp.userStarted resolves
  // inside the gesture's event, where the audio starts.
  let markUserStarted = null;
  const userStarted = new Promise((resolve) => { markUserStarted = resolve; });
  let gatePassed = false, gateOpen = null;
  const skipGate = settings.RUSH_GATE === '0' || (!!navigator.webdriver && settings.RUSH_GATE !== '1');
  function startGate(canvas) {
    if (!gateOpen) {
      gateOpen = site.gate(() => {
        gatePassed = true;
        audioUnlock();   // inside the gate's key, click or pad press: the context is made, or resumed, in that gesture
        markUserStarted();
      }, skipGate).then(() => site.reveal(canvas));
    }
    return gateOpen;
  }

  // ---- an instance of the app on its own canvas. env RUSH_MATCH_INSTANCE=1: no boot of its own, the page starts the match
  // (web_match.c); otherwise the game's own boot (single player, or the ONLINE screens). Resolves once main() has run.
  function createInstance(opts) {
    const canvas = opts.canvas || firstCanvas;
    // the match instance takes no page settings: its environment (in its memory before main) is the same on every peer
    const env = Object.assign({}, opts.inheritSettings === false ? {} : settings, opts.env || {});
    const label = opts.label || 'game';
    // RUSH_RENDER=wgpu: render2, the remastered world's WebGPU renderer, on a canvas under this one (render2/web/r2_game.js); its
    // setup makes this canvas's WebGL context transparent before the app creates it, then loads in the background
    const render2 = env.RUSH_RENDER === 'wgpu' && canvas === firstCanvas ? new Promise((done) => {
      const s = document.createElement('script');
      s.src = 'render2/r2_game.js';
      s.onload = () => { globalThis.rushRender2Setup(canvas).catch((e) => console.log('[render2] not used: ' + e.message)); done(); };
      s.onerror = () => { console.log('[render2] not staged (render2/web/stage.sh): the game renders as before'); done(); };
      document.head.appendChild(s);
    }) : Promise.resolve();
    return render2.then(() => new Promise((resolve, reject) => {
      let module = null, mainDone = false;
      const settle = () => {
        if (!module || !mainDone) return;
        liveInstances.add(module);
        governor.hqOff = autoLow();   // a new instance: the governor's choice applies from its start
        applyHighQuality(module);
        applyAudioInterp(module);
        applyPlayerNames(module);
        resolve(module);
      };
      createRush({
        canvas,
        arguments: [],
        instantiateWasm,
        preRun: [function (m) {
          m.ENV.RUSH_RESOURCES = '/res';
          for (const k in env) m.ENV[k] = env[k];
          // RUSH_BOOT_SCRIPT_LINES: a pad script (tools/playable/scripts format, lines separated by ';') for unattended runs
          // (or window.rushBootScriptLines, set by a test before the page loads: a whole recorded race, tools/parity/replay.mjs)
          const scriptLines = env.RUSH_BOOT_SCRIPT_LINES || (navigator.webdriver && window.rushBootScriptLines);
          if (scriptLines) {
            m.FS.writeFile('/boot_script.txt', scriptLines.split(';').join('\n') + '\n');
            m.ENV.RUSH_BOOT_SCRIPT = '/boot_script.txt';
          }
          installTexturePack(m);   // view only: the same game state on every peer with or without it
          // ?RUSH_UNLOCK_ALL=0: the app's "Unlock all" (on in this build) off, through the file system like /pack/off
          // (Rush2049-Win/src/game.c unlock_all); the match instance never sets the option
          if (settings.RUSH_UNLOCK_ALL === '0') {
            try { m.FS.mkdir('/unlock'); } catch (e) { /* exists */ }
            m.FS.writeFile('/unlock/off', '');
          }
          m.FS.mkdir('/shots');
          m.FS.mkdir('/pak');
          if (opts.pak !== false) {
            m.FS.mount(m.IDBFS, {}, "/pak");
            m.addRunDependency('pak');
            m.FS.syncfs(true, (err) => {
              if (err) console.warn('[pak] load failed: ' + err);
              m.removeRunDependency('pak');
            });
          }
        }],
        setStatus(text) { if (text) { status(text); moduleStatus(text, this); } },
        print: (text) => console.log(text),
        printErr: (text) => console.log((label === 'game' ? '' : '[' + label + '] ') + text),
        webRumble: rumble,
        // a fault: its own stack (the C functions with WEB_PROFILING=1 builds), for the logs
        onAbort: (what) => console.log(`[${label}] abort: ${what && what.stack ? what.stack : what}`),
        webShot: (path, frame, field) => saveShot(module, label, path, frame, field),
        webReady: () => { mainDone = true; settle(); },
      }).then((m) => { module = m; settle(); }, reject);
    })).then((module) => startGate(canvas).then(() => module));
  }

  // the Controller Pak's folder: saved after the game writes it
  function pakSaver(module) {
    let pakWrites = 0, pakSaving = false;
    return () => {
      const w = module._web_pak_writes();
      if (w === pakWrites || pakSaving) return;
      pakWrites = w; pakSaving = true;
      module.FS.syncfs(false, (err) => { pakSaving = false; if (err) console.warn('[pak] save failed: ' + err); });
    };
  }

  // drop an instance: its listeners and its WebGL context (its memory goes with the last reference to the module)
  function destroyInstance(module) {
    try { if (module._web_instance_release) module._web_instance_release(); } catch (e) { console.warn('[instance] release: ' + e); }
    try {
      const gl = module.canvas.getContext('webgl2');
      const lose = gl && gl.getExtension('WEBGL_lose_context');
      if (lose) lose.loseContext();
    } catch (e) { /* no context */ }
    if (audio.module === module) audio.module = null;
    liveInstances.delete(module);
  }

  window.RushApp = { settings, status, sizeCanvas, firstCanvas, createInstance, destroyInstance, pollGamepad, audioAttach, audioPump, frameGovernor, governorBench,
                     audioWorkerFeed, audioSinc, compiledModule: () => compiledWasm,
                     audioContextStart, audioRunning, pakSaver, audio, userStarted };

  site.deviceCheck().then(() => {
    compiledWasm = fetchWasm();   // the module's code downloads alongside the page's own checks
    compiledWasm.catch(() => {});
    return Promise.all([loadTexturePack(), takeInvite(), loadBundledPack()]);
  }).then(([files]) => {
    texturePack = files;
    texturePackControls();
    highQualityControl();
    sizeCanvas(firstCanvas);
    start();
  }).catch(fail);

  function start() {
    if (settings.RUSH_ROLLBACK_TEST === '1') {   // the rollback test of the browser app (web/test/rollback_browser.mjs)
      import('./online-page.js').then((page) => page.startRollbackTest(window.RushApp)).catch((e) => {
        status('rollback test failed: ' + e);
        fail(e);
      });
      return;
    }
    if (settings.RUSH_LEADERBOARD) {   // the leaderboards (web/online/src/browser/leaderboard-page.ts): solo runs, boards, ghosts
      import('./online-page.js').then((page) => page.startLeaderboardPage(window.RushApp)).catch((e) => {
        status('leaderboard page failed: ' + e);
        fail(e);
      });
      return;
    }
    if (settings.RUSH_ONLINE_LOBBY) {
      import('./online-page.js').then((page) => page.startOnlinePage(window.RushApp)).catch((e) => {
        status('online page failed: ' + e);
        fail(e);
      });
      return;
    }

    // ---- single player: one instance, one web_frame per display refresh
    createInstance({ canvas: firstCanvas }).then((module) => {
      status('running');
      firstCanvas.focus();
      window.rushReady = true;
      window.rushModule = module;
      audioAttach(module);
      audioContextStart();
      const savePak = pakSaver(module);
      let frames = 0, lastFrameAt = 0;
      function frame(at) {
        const w0 = performance.now();
        pollGamepad(module);
        module._web_frame();
        audioPump(module);
        frameGovernor(performance.now() - w0, lastFrameAt ? at - lastFrameAt : 0);
        lastFrameAt = at;
        savePak();
        frames++;
        // the sound hint only where no gate press came first (?RUSH_GATE=0, automation): the gate's press already resumed it
        if (dev && frames % 30 === 0) status('field ' + module._web_field() + (audioRunning() || !skipGate ? '' : '  (press a key or click for sound)'));
        requestAnimationFrame(frame);
      }
      requestAnimationFrame(frame);
    }).catch(fail);
  }
})();
