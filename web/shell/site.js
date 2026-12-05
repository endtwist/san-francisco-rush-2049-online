// web/shell/site.js -- the page around the game (index.html, site.css): the loading screen and its progress, the start gate,
// the touch-only device note, the corner buttons (fullscreen, settings), the settings panel, the controls help (Kenney's glyphs,
// prompts.svg; the player's own controls once web/online's controls-screen.ts is installed, with its CONTROLS screen), toasts. No game logic: shell.js drives it through window.RushSite.
//
// ?dev=1 shows the developer controls instead of hiding them (the status line, the texture pack picker, High quality).
'use strict';

(function () {
  const query = new URLSearchParams(location.search);
  const dev = query.get('dev') === '1';
  if (dev) document.body.classList.add('dev');
  const $ = (id) => document.getElementById(id);
  const storage = {
    get(key) { try { return localStorage.getItem(key); } catch (e) { return null; } },
    set(key, value) { try { localStorage.setItem(key, value); } catch (e) { /* no storage: this page only */ } },
  };

  // ---- loading progress
  const fill = document.querySelector('#loader-progress .progress-fill');
  let shownFraction = 0;
  const mb = (bytes) => (bytes / 1048576).toFixed(1);
  function progress(loaded, total) {
    if (!(total > 0)) return;
    const fraction = Math.min(1, Math.max(shownFraction, loaded / total));   // never goes back
    shownFraction = fraction;
    fill.style.width = (fraction * 100).toFixed(1) + '%';
    $('loader-bytes').textContent = mb(Math.min(loaded, total)) + ' / ' + mb(total) + ' MB';
  }
  function step(text) { $('loader-step').textContent = text; }

  // ---- toasts
  function toast(kind, title, text, ms) {
    const el = document.createElement('div');
    el.className = 'toast frame ' + (kind || 'info');
    el.setAttribute('role', kind === 'error' ? 'alert' : 'status');
    const bar = document.createElement('i'); bar.className = 'bar';
    const strong = document.createElement('strong'); strong.textContent = title;
    el.append(bar, strong);
    if (text) { const span = document.createElement('span'); span.textContent = text; el.append(span); }
    $('toasts').append(el);
    const close = () => { el.classList.add('leaving'); setTimeout(() => el.remove(), 450); };
    el.addEventListener('click', close);
    setTimeout(close, ms || 7000);
    return el;
  }

  // ---- a failure the player has to see (the loader comes back over the game)
  function fatal(title, text) {
    const loader = $('loader');
    loader.hidden = false;
    loader.classList.remove('leaving');
    $('loader-progress').hidden = true;
    $('gate').hidden = true;
    $('device-note').hidden = true;
    $('fatal-title').textContent = title;
    $('fatal-text').textContent = text || '';
    $('fatal').hidden = false;
  }

  // ---- touch-only devices: say what the game needs before downloading 45 MB
  function deviceCheck() {
    const touchOnly = matchMedia('(any-pointer: coarse)').matches && !matchMedia('(any-pointer: fine)').matches;
    const pads = navigator.getGamepads ? Array.from(navigator.getGamepads()).filter(Boolean) : [];
    if (!touchOnly || pads.length) return Promise.resolve();
    $('loader-progress').hidden = true;
    $('device-note').hidden = false;
    return new Promise((resolve) => {
      const go = () => {
        window.removeEventListener('gamepadconnected', go);
        $('device-note').hidden = true;
        $('loader-progress').hidden = false;
        resolve();
      };
      $('device-continue').addEventListener('click', go, { once: true });
      window.addEventListener('gamepadconnected', go);
    });
  }

  // ---- the start gate: the first key, click or gamepad button. onGesture runs inside that event (audio may start there: the
  // browsers' autoplay rule). The key itself is kept from the game.
  function gate(onGesture, skip) {
    step('Ready');
    $('loader-progress').classList.add('done');
    if (skip) { onGesture(); return Promise.resolve(); }
    const button = $('gate');
    button.hidden = false;
    return new Promise((resolve) => {
      let done = false, polling = 0;
      const finish = (ev) => {
        if (done) return;
        if (ev && ev.type === 'keydown' && ['Shift', 'Control', 'Alt', 'Meta', 'CapsLock', 'Tab'].includes(ev.key)) return;
        done = true;
        if (ev) { ev.preventDefault(); ev.stopImmediatePropagation(); }
        window.removeEventListener('keydown', finish, true);
        $('loader').removeEventListener('pointerdown', finish);
        cancelAnimationFrame(polling);
        onGesture();
        resolve();
      };
      window.addEventListener('keydown', finish, true);
      $('loader').addEventListener('pointerdown', finish);
      const pollPads = () => {
        const pads = navigator.getGamepads ? navigator.getGamepads() : [];
        for (const p of pads) if (p && p.buttons.some((b) => b.pressed)) { finish(null); return; }
        polling = requestAnimationFrame(pollPads);
      };
      polling = requestAnimationFrame(pollPads);
      button.focus({ preventScroll: true });
    });
  }

  // ---- into the game: the loader fades out, the corner buttons and the controls help come in
  let revealed = false;
  function reveal(canvas) {
    if (revealed) return;
    revealed = true;
    document.body.classList.remove('booting');
    $('loader').classList.add('leaving');
    setTimeout(() => { $('loader').hidden = true; }, 950);
    $('chrome').hidden = false;
    if (canvas) canvas.focus({ preventScroll: true });
    const seen = Number(storage.get('rush2049-controls-seen') || 0);
    if (seen < 3) {
      storage.set('rush2049-controls-seen', String(seen + 1));
      setTimeout(() => showControls(9000), 1200);
    }
  }

  // ---- pointer: the corner buttons while it moves, no cursor over the game when it rests
  let idleTimer = 0;
  window.addEventListener('pointermove', () => {
    if (!revealed) return;
    document.body.classList.add('pointer-active');
    document.body.classList.remove('cursor-idle');
    clearTimeout(idleTimer);
    idleTimer = setTimeout(() => {
      document.body.classList.remove('pointer-active');
      if ($('settings').hidden) document.body.classList.add('cursor-idle');
    }, 2500);
  });

  // ---- fullscreen
  function toggleFullscreen() {
    if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
    else if (document.documentElement.requestFullscreen) document.documentElement.requestFullscreen({ navigationUI: 'hide' }).catch(() => {});
  }
  document.addEventListener('fullscreenchange', () => {
    const on = !!document.fullscreenElement;
    document.body.classList.toggle('fullscreen', on);
    $('settings-fullscreen').textContent = on ? 'Exit fullscreen' : 'Fullscreen';
    $('open-fullscreen').setAttribute('aria-label', on ? 'Exit fullscreen' : 'Fullscreen');
  });
  if (!document.documentElement.requestFullscreen) { $('open-fullscreen').hidden = true; $('settings-fullscreen').disabled = true; }
  $('open-fullscreen').addEventListener('click', toggleFullscreen);
  $('settings-fullscreen').addEventListener('click', toggleFullscreen);

  // ---- controls help: what the keyboard map (Rush2049-Win/src/game.c pad_poll) and the gamepad map (shell.js) do in the game
  const CONTROLS = [
    ['Steer', [['key-arrows', 'glyph-wide'], 'or', ['key-a'], ['key-d']], [['pad-stick-l']]],
    ['Gas', [['key-up'], 'or', ['key-w']], [['pad-rt'], 'or', ['pad-a']]],
    ['Brake', [['key-down'], 'or', ['key-s']], [['pad-lt'], 'or', ['pad-b']]],
    ['Wings', [['key-space', 'glyph-wide']], [['pad-y']]],
    ['Pause', [['key-enter']], [['pad-menu']]],
    ['Select', [['key-enter'], 'or', ['key-x']], [['pad-a']]],
    ['Back', [['key-escape']], [['pad-b']]],
  ];
  function glyphs(list) {
    const cell = document.createElement('div');
    cell.className = 'keys';
    for (const item of list) {
      if (typeof item === 'string') { const or = document.createElement('span'); or.className = 'or'; or.textContent = item; cell.append(or); continue; }
      const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
      svg.setAttribute('class', 'glyph' + (item[1] ? ' ' + item[1] : ''));
      svg.setAttribute('aria-hidden', 'true');
      const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
      use.setAttribute('href', 'prompts.svg#' + item[0]);
      svg.append(use);
      cell.append(svg);
    }
    return cell;
  }
  function controlsTable() {
    const grid = document.createElement('div');
    grid.className = 'controls';
    for (const h of ['', 'Keyboard', 'Gamepad']) { const d = document.createElement('div'); d.className = 'head'; d.textContent = h; grid.append(d); }
    for (const [action, keys, pad] of CONTROLS) {
      const a = document.createElement('div'); a.className = 'action'; a.textContent = action;
      grid.append(a, glyphs(keys), glyphs(pad));
    }
    return grid;
  }
  // the player's own controls (web/online controls-screen.ts, RushSite.setControls): the tables follow them, and the settings panel
  // opens the CONTROLS screen. Until then (or without the online page) the tables are the default map above.
  let controls = null;
  const card = $('controls-card');
  const cardTitle = document.createElement('h2'); cardTitle.textContent = 'Controls';
  const cardHint = document.createElement('p'); cardHint.className = 'hint'; cardHint.textContent = 'F1 shows or hides this.';
  let cardTable = controlsTable();
  card.append(cardTitle, cardTable, cardHint);
  let settingsTable = controlsTable();
  $('settings-controls').append(settingsTable);
  function showControlsTables() {
    if (!controls) return;
    const a = controls.summary(), b = controls.summary();
    cardTable.replaceWith(a); cardTable = a;
    settingsTable.replaceWith(b); settingsTable = b;
  }
  function setControls(api) {
    controls = api;
    $('settings').append(api.panel);
    $('settings-customize').hidden = false;
    $('settings-customize').addEventListener('click', () => api.open());
    api.subscribe(showControlsTables);
    showControlsTables();
  }
  let cardTimer = 0;
  function showControls(ms) {
    clearTimeout(cardTimer);
    card.classList.remove('leaving');
    card.hidden = false;
    if (ms) cardTimer = setTimeout(hideControls, ms);
  }
  function hideControls() {
    clearTimeout(cardTimer);
    card.classList.add('leaving');
    cardTimer = setTimeout(() => { card.hidden = true; }, 600);
  }

  // ---- settings: graphics (shell.js says what it is and applies it), fullscreen, the controls
  let graphics = null;   // {get(): 'enhanced'|'original', set(value): boolean (true: a restart applies it), reduced(): null|'frames'|'bench'}
  const GRAPHICS_NOTES = {
    enhanced: 'Remastered textures and cars, widescreen, smooth edges.',
    original: 'The 1999 look, in 4:3.',
  };
  // the page runs with high quality off although Enhanced is set: the frame governor (shell.js) found this device behind
  const GRAPHICS_REDUCED = {
    frames: 'Running reduced: high quality is off because the game fell behind on this device. Select Enhanced to keep it on.',
    bench: 'Running reduced for this race: this device measured slow. Select Enhanced to keep high quality on.',
  };
  function showGraphics(value, pending) {
    for (const b of document.querySelectorAll('[data-graphics]')) b.setAttribute('aria-checked', String(b.dataset.graphics === value));
    const reduced = !pending && value === 'enhanced' && graphics && graphics.reduced ? graphics.reduced() : null;
    $('graphics-note').textContent = reduced ? GRAPHICS_REDUCED[reduced] : GRAPHICS_NOTES[value] || '';
    $('graphics-restart').hidden = !pending;
  }
  for (const b of document.querySelectorAll('[data-graphics]')) {
    b.addEventListener('click', () => {
      if (!graphics) return;
      const pending = graphics.set(b.dataset.graphics);
      showGraphics(b.dataset.graphics, pending);
    });
  }
  $('graphics-apply').addEventListener('click', () => location.reload());
  // Show player names: {get(): 'on'|'off', set(value)} (shell.js keeps it and applies it to the running game at once)
  let playerNames = null;
  function showPlayerNames(value) {
    for (const b of document.querySelectorAll('[data-names]')) b.setAttribute('aria-checked', String(b.dataset.names === value));
  }
  for (const b of document.querySelectorAll('[data-names]')) {
    b.addEventListener('click', () => {
      if (!playerNames) return;
      playerNames.set(b.dataset.names);
      showPlayerNames(b.dataset.names);
    });
  }
  function openSettings() {
    if (graphics) showGraphics(graphics.get(), !$('graphics-restart').hidden);
    if (playerNames) showPlayerNames(playerNames.get());
    $('settings').hidden = false;
    document.body.classList.remove('cursor-idle');
    $('close-settings').focus({ preventScroll: true });
  }
  function closeSettings(canvas) {
    if (controls) controls.hide();
    $('settings').hidden = true;
    const game = canvas || document.querySelector('#stage > canvas:not([style*="display: none"])');
    if (game) game.focus({ preventScroll: true });
  }
  $('open-settings').addEventListener('click', openSettings);
  $('close-settings').addEventListener('click', () => closeSettings());
  $('settings').addEventListener('pointerdown', (ev) => { if (ev.target === $('settings')) closeSettings(); });

  // keys the page keeps from the game: F1 (controls), and every key while the settings are open (Escape closes them). Only
  // key presses: a key let go still reaches the game, so none stays held.
  window.addEventListener('keydown', (ev) => {
    if (!revealed) return;
    if (!$('settings').hidden) {
      if (controls && controls.isOpen() && controls.key(ev)) {   // the CONTROLS screen: a key for a control, or Escape back
        ev.preventDefault();
        ev.stopImmediatePropagation();
        return;
      }
      if (ev.key === 'Escape') closeSettings();
      if (!['Tab', 'Enter', ' '].includes(ev.key)) ev.preventDefault();   // Tab moves, Enter / Space press the focused button
      ev.stopImmediatePropagation();
      return;
    }
    if (ev.key === 'F1') {
      ev.preventDefault();
      ev.stopImmediatePropagation();
      if (card.hidden || card.classList.contains('leaving')) showControls(0); else hideControls();
    }
  }, true);

  window.RushSite = {
    dev, progress, step, toast, fatal, deviceCheck, gate, reveal, showControls, hideControls, openSettings,
    setGraphics(handlers) { graphics = handlers; },
    setPlayerNames(handlers) { playerNames = handlers; },
    setControls,
    openControls() { if (controls) controls.open(); },
  };
})();
