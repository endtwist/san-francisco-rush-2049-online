/**
 * The browser app's leaderboard page (web/shell/index.html?RUSH_LEADERBOARD=<lobby url>; loaded by web/shell/shell.js).
 *
 * A small panel under the game's canvas: the player's name (leaderboard-client.ts identity), a board (top 10, the
 * player's own best and rank), and a run's setup. A run is played solo in a match instance of the app from the board's
 * direct start (online/lib/leaderboards/solo-run.ts), one tick per 60 Hz frame with the local pad (keyboard or gamepad).
 * The pads of every tick are the run's input log; at its end the run is submitted with the log, its seed, setup, build
 * id and claimed result, and the lobby replays it before it reaches the board.
 *
 * Ghosts (a board entry's GHOST button): the entry's input log is downloaded and replayed by a second, hidden instance
 * of the app in lockstep with the player's run, from the same direct start and seed as its own run had. Before each of
 * the player's ticks the ghost instance runs its tick, and its car's pose goes to the player's instance, which draws the
 * player's car model a second time at that pose, translucent (render/ghost_car.h). The ghost is not in the player's
 * simulation or in the player's input log, so the run stays verifiable.
 *
 * Settings: RUSH_LEADERBOARD the lobby's base URL; RUSH_LB_NAME a first name; RUSH_LB_AUTOPILOT=1 the car drives itself (gas
 * and the drone pilot); RUSH_LB_TICKS_PER_FRAME=N run N ticks a frame (a fast test run; default: the 60 Hz clock).
 * window.rushLeaderboard is the page's state and its actions for tests (web/test/leaderboard_e2e.mjs).
 */
import {
  CAR_COUNT,
  DIRECTIONS,
  RACE_TRACKS,
  STUNT_ARENAS,
  boardInfo,
  boardsOfRun,
  formatValue,
  type BoardInfo,
  type Direction,
  type RunMode,
  type RunResult,
  type RunSetup,
} from '../../../../online/lib/leaderboards/boards.js';
import { decodeInputLog, encodeInputLog } from '../../../../online/lib/leaderboards/input-log.js';
import { SoloRun, type SoloModuleExports } from '../../../../online/lib/leaderboards/solo-run.js';
import {
  LeaderboardClient,
  LeaderboardError,
  ghostReplaysOn,
  loadIdentity,
  saveIdentity,
  type BoardView,
  type StoredRun,
  type SubmitResult,
} from '../leaderboard-client.js';
import { LocalPad, autopilotPad } from './local-pad.js';

type RunModule = SoloModuleExports & {
  canvas: HTMLCanvasElement;
  _web_match_frame(wantHash: number): number;
  _web_capture_next(namePtr: number): void;
  _gcb_web_autopilot_stick(port: number): number;
  _gcb_web_ghost_models_drawn(): number;
};

/** web/shell/shell.js window.RushApp */
interface RushApp {
  settings: Record<string, string>;
  status(text: string): void;
  sizeCanvas(canvas: HTMLCanvasElement): void;
  firstCanvas: HTMLCanvasElement;
  createInstance(opts: {
    canvas: HTMLCanvasElement;
    env?: Record<string, string>;
    label?: string;
    pak?: boolean;
    inheritSettings?: boolean;
  }): Promise<RunModule>;
  destroyInstance(m: RunModule): void;
  pollGamepad(m: RunModule): void;
  audioAttach(m: RunModule | null): void;
  audioPump(m: RunModule): void;
  audioContextStart(): Promise<void>;
}

/** Percentiles of a list of per-frame times (ms). */
function percentiles(samples: number[]): { frames: number; mean: number; p50: number; p95: number; p99: number; max: number } {
  const s = samples.slice().sort((a, b) => a - b);
  const at = (q: number) => (s.length ? s[Math.min(s.length - 1, Math.floor(q * s.length))] : 0);
  const r = (v: number) => Math.round(v * 1000) / 1000;
  return {
    frames: s.length,
    mean: r(s.reduce((a, b) => a + b, 0) / (s.length || 1)),
    p50: r(at(0.5)),
    p95: r(at(0.95)),
    p99: r(at(0.99)),
    max: r(s.length ? s[s.length - 1] : 0),
  };
}

interface RunLog {
  setup: RunSetup;
  ghostRunId: string | null;
  ticks: number;
  result: RunResult | null;
  submit: SubmitResult | { error: string; status: number; body: unknown } | null;
  /** The player's car pose after every tick (web_car_pose: 12 floats of the model's root, then the physics position). */
  poses: (number[] | null)[];
  /** The ghost instance's car pose after every tick it ran. */
  ghostPoses: (number[] | null)[];
  /** Per display frame: the player's ticks with the drawing, and the ghost instance's ticks alone (ms). */
  frameWorkMs: number[];
  ghostMs: number[];
  ghostModelsDrawn: number;
  captures: string[];
}

interface PageState {
  phase: 'loading' | 'idle' | 'starting' | 'running' | 'submitting' | 'error';
  error: string | null;
  buildId: string | null;
  name: string;
  playerId: string | null;
  board: BoardView | null;
  runs: RunLog[];
  /** Actions for tests. */
  startRun(setup: RunSetup, ghostRunId?: string | null): Promise<void>;
  showBoard(id: string): Promise<void>;
  setName(name: string): Promise<void>;
  /** Capture the frame drawn after tick `tick` of the current run (/shots/<name> through RUSH_SHOT's path: window.rushShots). */
  captureAt(tick: number, name: string): void;
  costs(run: number): { frameWork: ReturnType<typeof percentiles>; ghost: ReturnType<typeof percentiles> };
}

/** The cars as the game's car list orders them (0-12). */
const CAR_NAMES = Array.from({ length: CAR_COUNT }, (_, i) => `Car ${i + 1}`);

export async function startLeaderboardPage(app: RushApp): Promise<void> {
  const settings = app.settings;
  const lobby = settings.RUSH_LEADERBOARD;
  const autopilot = settings.RUSH_LB_AUTOPILOT === '1';
  const fastTicks = Number(settings.RUSH_LB_TICKS_PER_FRAME || 0);
  const storage = (() => {
    try {
      return window.localStorage;
    } catch {
      return null;
    }
  })();
  const identity = loadIdentity(storage, settings.RUSH_LB_NAME || 'RACER');
  if (settings.RUSH_LB_NAME) identity.name = settings.RUSH_LB_NAME.toUpperCase();
  const client = new LeaderboardClient(lobby, identity);
  const pad = new LocalPad();
  const captureRequests = new Map<number, string>();

  const page: PageState = {
    phase: 'loading',
    error: null,
    buildId: null,
    name: identity.name,
    playerId: null,
    board: null,
    runs: [],
    startRun: (setup, ghost) => startRun(setup, ghost ?? null),
    showBoard: (id) => showBoard(id),
    setName: (name) => setName(name),
    captureAt: (tick, name) => captureRequests.set(tick, name),
    costs: (i) => ({ frameWork: percentiles(page.runs[i].frameWorkMs), ghost: percentiles(page.runs[i].ghostMs) }),
  };
  (window as unknown as { rushLeaderboard: PageState }).rushLeaderboard = page;

  // ---- the panel
  const style = document.createElement('style');
  style.textContent = `
    #lb { width: min(640px, calc(100vw - 32px)); margin: 8px 16px 0; font: 13px/1.45 system-ui, sans-serif; color: var(--fg); }
    #lb .row { display: flex; flex-wrap: wrap; gap: 6px 10px; align-items: center; margin: 6px 0; }
    #lb select, #lb input, #lb button { font: inherit; background: #111; color: var(--fg); border: 1px solid #333; border-radius: 3px; padding: 2px 6px; }
    #lb button { cursor: pointer; } #lb button:disabled { opacity: .45; cursor: default; }
    #lb table { width: 100%; border-collapse: collapse; margin-top: 4px; font-variant-numeric: tabular-nums; }
    #lb td, #lb th { padding: 2px 6px; text-align: left; border-bottom: 1px solid #1c1c1c; }
    #lb th { color: var(--dim); font-weight: normal; } #lb tr.you td { color: #fff; }
    #lb .msg { color: var(--dim); min-height: 1.4em; } #lb .err { color: #e87b6b; }
    #lb h2 { font-size: 13px; font-weight: 600; margin: 10px 0 2px; letter-spacing: .04em; }`;
  document.head.append(style);
  const panel = document.createElement('div');
  panel.id = 'lb';
  panel.innerHTML = `
    <div class="row"><label>Name <input id="lb-name" maxlength="12" size="12"></label><button id="lb-name-save">Save name</button>
      <span class="msg" id="lb-name-msg"></span></div>
    <h2>Board</h2>
    <div class="row">
      <select id="lb-mode"><option value="race">Race</option><option value="stunt">Stunt</option></select>
      <select id="lb-track"></select>
      <select id="lb-dir">${DIRECTIONS.map((d) => `<option value="${d}">${d}</option>`).join('')}</select>
      <select id="lb-metric"><option value="time">Race time</option><option value="lap">Best lap</option></select>
      <button id="lb-refresh">Refresh</button>
    </div>
    <table><thead><tr><th>#</th><th>Name</th><th id="lb-col">Time</th><th>Car</th><th></th></tr></thead><tbody id="lb-rows"></tbody></table>
    <div class="msg" id="lb-you"></div>
    <h2>Run</h2>
    <div class="row">
      <select id="lb-car">${CAR_NAMES.slice(0, CAR_COUNT).map((n, i) => `<option value="${i}"${i === 2 ? ' selected' : ''}>${n}</option>`).join('')}</select>
      <select id="lb-paint"><option value="-1">Own paint</option><option value="0">Paint 1</option><option value="1">Paint 2</option><option value="2">Paint 3</option></select>
      <button id="lb-go">Race</button><button id="lb-practice">Practice</button><button id="lb-quit" disabled>Quit run</button>
      <span class="msg" id="lb-ghost"></span>
    </div>
    <div class="msg" id="lb-msg"></div>`;
  app.firstCanvas.parentElement!.insertBefore(panel, document.getElementById('status'));
  const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
  const nameInput = $<HTMLInputElement>('lb-name');
  const modeSel = $<HTMLSelectElement>('lb-mode');
  const trackSel = $<HTMLSelectElement>('lb-track');
  const dirSel = $<HTMLSelectElement>('lb-dir');
  const metricSel = $<HTMLSelectElement>('lb-metric');
  const msg = (text: string, error = false) => {
    const el = $('lb-msg');
    el.textContent = text;
    el.className = error ? 'msg err' : 'msg';
  };
  nameInput.value = identity.name;

  const selectedBoard = (): BoardInfo =>
    modeSel.value === 'stunt'
      ? boardInfo({ metric: 'stunt', track: Number(trackSel.value) })
      : boardInfo({ metric: metricSel.value as 'time' | 'lap', track: Number(trackSel.value), direction: dirSel.value as Direction });
  const fillTracks = () => {
    const n = modeSel.value === 'stunt' ? STUNT_ARENAS : RACE_TRACKS;
    const keep = Math.min(Number(trackSel.value || 0), n - 1);
    trackSel.innerHTML = Array.from({ length: n }, (_, i) => `<option value="${i}">${modeSel.value === 'stunt' ? 'Arena' : 'Track'} ${i + 1}</option>`).join('');
    trackSel.value = String(keep);
    const race = modeSel.value === 'race';
    dirSel.disabled = metricSel.disabled = !race;
    $<HTMLButtonElement>('lb-practice').disabled = !race || page.phase === 'running';
  };
  fillTracks();

  let ghostPick: StoredRun | null = null;
  const showGhostPick = () => {
    $('lb-ghost').textContent = ghostPick ? `Ghost: ${ghostPick.name} (${CAR_NAMES[ghostPick.setup.car]})` : '';
  };

  async function showBoard(id: string) {
    const view = await client.board(id);
    page.board = view;
    const b = view.board;
    $('lb-col').textContent = b.metric === 'stunt' ? 'Score' : b.metric === 'lap' ? 'Lap' : 'Time';
    const rows = $('lb-rows');
    rows.innerHTML = '';
    const line = (e: BoardView['entries'][number], you: boolean) => {
      const tr = document.createElement('tr');
      if (you) tr.className = 'you';
      const ghostOk = ghostReplaysOn(e, page.buildId);
      tr.innerHTML = `<td>${e.rank}</td><td></td><td>${formatValue(b, e.value)}</td><td>${CAR_NAMES[e.car] ?? e.car}</td><td></td>`;
      tr.children[1].textContent = e.name;
      const btn = document.createElement('button');
      btn.textContent = 'Ghost';
      btn.disabled = !ghostOk;
      btn.title = ghostOk ? 'Race this run as a ghost' : 'played on another build, and not re-validated on this one: its ghost would not replay';
      btn.dataset.runId = e.runId;
      btn.onclick = () => void pickGhost(e.runId);
      tr.children[4].append(btn);
      rows.append(tr);
    };
    for (const e of view.entries) line(e, e.playerId === client.playerId);
    if (view.you && !view.entries.some((e) => e.playerId === view.you!.playerId)) line(view.you, true);
    $('lb-you').textContent = view.you
      ? `Your best: ${formatValue(b, view.you.value)}, rank ${view.you.rank} of ${view.total}`
      : `${view.total} ${view.total === 1 ? 'entry' : 'entries'}`;
  }

  async function pickGhost(runId: string) {
    const { run } = await client.run(runId);
    ghostPick = run;
    showGhostPick();
    msg(`Ghost picked. Race starts a run on ${boardInfo({ metric: run.setup.mode === 'stunt' ? 'stunt' : 'time', track: run.setup.track, direction: run.setup.direction }).title}.`);
  }

  async function setName(name: string) {
    try {
      const r = await client.setName(name);
      nameInput.value = r.name;
      page.name = r.name;
      page.playerId = r.playerId;
      saveIdentity(storage, identity);
      $('lb-name-msg').textContent = 'saved';
    } catch (e) {
      $('lb-name-msg').textContent = e instanceof LeaderboardError && e.code === 'name_taken' ? 'that name belongs to another player' : String(e);
      throw e;
    }
  }

  $('lb-name-save').onclick = () => void setName(nameInput.value).catch(() => undefined);
  modeSel.onchange = () => {
    fillTracks();
    void showBoard(selectedBoard().id);
  };
  for (const el of [trackSel, dirSel, metricSel]) el.onchange = () => void showBoard(selectedBoard().id);
  $('lb-refresh').onclick = () => void showBoard(selectedBoard().id);

  const setupFromPanel = (mode: RunMode): RunSetup => ({
    mode,
    track: Number(trackSel.value),
    direction: mode === 'stunt' ? 'forward' : (dirSel.value as Direction),
    car: Number($<HTMLSelectElement>('lb-car').value),
    paint: Number($<HTMLSelectElement>('lb-paint').value),
    seed: crypto.getRandomValues(new Uint32Array(1))[0],
  });
  $('lb-go').onclick = () => {
    // with a ghost picked, the run is on the ghost's board (its track, direction and mode)
    const setup = ghostPick ? { ...setupFromPanel(ghostPick.setup.mode), track: ghostPick.setup.track, direction: ghostPick.setup.direction } : setupFromPanel(modeSel.value as RunMode);
    void startRun(setup, ghostPick?.runId ?? null);
  };
  $('lb-practice').onclick = () => {
    const setup = setupFromPanel('practice');
    if (ghostPick && ghostPick.setup.mode !== 'stunt') Object.assign(setup, { track: ghostPick.setup.track, direction: ghostPick.setup.direction });
    void startRun(setup, ghostPick && ghostPick.setup.mode !== 'stunt' ? ghostPick.runId : null);
  };

  // ---- runs
  let quit = false;
  let runCanvas: HTMLCanvasElement | null = null;
  $('lb-quit').onclick = () => (quit = true);

  async function startRun(setup: RunSetup, ghostRunId: string | null) {
    if (page.phase === 'running' || page.phase === 'starting' || page.phase === 'submitting') throw new Error('a run is on');
    page.phase = 'starting';
    quit = false;
    for (const id of ['lb-go', 'lb-practice']) $<HTMLButtonElement>(id).disabled = true;
    $<HTMLButtonElement>('lb-quit').disabled = false;
    const log: RunLog = {
      setup,
      ghostRunId,
      ticks: 0,
      result: null,
      submit: null,
      poses: [],
      ghostPoses: [],
      frameWorkMs: [],
      ghostMs: [],
      ghostModelsDrawn: 0,
      captures: [],
    };
    page.runs.push(log);
    let module: RunModule | null = null;
    let lastFrame: HTMLCanvasElement | null = null;
    let ghostModule: RunModule | null = null;
    const ghostCanvas = document.createElement('canvas');
    // every run draws on a canvas of its own: a dropped instance loses its WebGL context, and a canvas keeps a lost context
    const canvas = document.createElement('canvas');
    canvas.className = app.firstCanvas.className;
    canvas.tabIndex = 0;
    canvas.width = app.firstCanvas.width;
    canvas.height = app.firstCanvas.height;
    app.sizeCanvas(canvas);
    canvas.oncontextmenu = (e) => e.preventDefault();
    runCanvas?.remove();
    runCanvas = canvas;
    app.firstCanvas.style.display = 'none';
    app.firstCanvas.after(canvas);
    try {
      msg('starting the run…');
      module = await app.createInstance({ canvas, env: { RUSH_MATCH_INSTANCE: '1' }, label: 'run', pak: false, inheritSettings: false });
      const run = new SoloRun(module, setup, { resources: '/res' });
      let ghost: { run: SoloRun; pads: Uint32Array; t: number } | null = null;
      if (ghostRunId) {
        const { run: stored } = await client.run(ghostRunId);
        if (!ghostReplaysOn(stored, page.buildId)) throw new Error(`the ghost was played on build ${stored.buildId} and is not valid on this page's build ${page.buildId}`);
        const pads = await decodeInputLog(stored.log);
        ghostCanvas.width = 64;
        ghostCanvas.height = 48;
        ghostCanvas.style.display = 'none';
        document.body.append(ghostCanvas);
        ghostModule = await app.createInstance({ canvas: ghostCanvas, env: { RUSH_MATCH_INSTANCE: '1' }, label: 'ghost', pak: false, inheritSettings: false });
        ghost = { run: new SoloRun(ghostModule, stored.setup, { resources: '/res', frameRecording: false }), pads, t: 0 };
        msg(`racing ${stored.name}'s ghost (${formatValue(boardInfo({ metric: stored.setup.mode === 'stunt' ? 'stunt' : 'time', track: stored.setup.track, direction: stored.setup.direction }), stored.setup.mode === 'stunt' ? stored.result.stuntScore : stored.result.timeMs)})`);
      } else msg(setup.mode === 'practice' ? 'practice: no time is posted' : 'racing');
      app.audioAttach(module);
      void app.audioContextStart();
      canvas.focus();
      const pads: number[] = [];
      page.phase = 'running';
      const t0 = performance.now();
      const nameBuf = module._malloc(256);
      await new Promise<void>((resolve, reject) => {
        const frame = () => {
          try {
            const m = module!;
            app.pollGamepad(m);
            const f0 = performance.now();
            const due = Math.floor(((f0 - t0) * 60) / 1000) + 1;
            const want = fastTicks > 0 ? fastTicks : Math.max(0, Math.min(4, due - pads.length));
            let ghostMs = 0;
            let over = false;
            for (let k = 0; k < want && !over; k++) {
              const t = pads.length;
              if (ghost) {
                const g0 = performance.now();
                if (ghost.t < ghost.pads.length) ghost.run.advance(ghost.pads[ghost.t++]);
                const gp = ghost.run.pose();
                run.setGhost(gp);
                log.ghostPoses[t] = gp ? Array.from(gp) : null;
                ghostMs += performance.now() - g0;
              }
              m._gcb_web_frame_recording(k >= want - 2 ? 1 : 0);   // only the frame shown is built
              const p = autopilot ? autopilotPad(m._gcb_web_autopilot_stick(0)) : pad.read();
              pads.push(p);
              over = run.advance(p);
              const pose = run.pose();
              log.poses[t] = pose ? Array.from(pose) : null;
              const shot = captureRequests.get(t);
              if (shot) {
                const bytes = new TextEncoder().encode(shot);
                new Uint8Array(m.memory.buffer).set([...bytes, 0], nameBuf);
                m._web_capture_next(nameBuf);
                log.captures.push(shot);
                captureRequests.delete(t);
              }
            }
            m._web_match_frame(0);
            app.audioPump(m);
            if (want > 0) {
              log.frameWorkMs.push(performance.now() - f0 - ghostMs);
              if (ghost) log.ghostMs.push(ghostMs);
            }
            log.ticks = pads.length;
            if (pads.length % 60 === 0) app.status(`run: tick ${pads.length}${ghost ? `, ghost tick ${ghost.t}` : ''}`);
            if (over || quit) {
              // the last frame, kept on screen once the instance (and its WebGL context) is gone
              const still = document.createElement('canvas');
              still.width = canvas.width;
              still.height = canvas.height;
              still.className = canvas.className;
              app.sizeCanvas(still);
              still.getContext('2d')?.drawImage(canvas, 0, 0);
              lastFrame = still;
              log.result = run.result();
              log.ghostModelsDrawn = m._gcb_web_ghost_models_drawn();
              resolve();
              return;
            }
          } catch (e) {
            reject(e instanceof Error ? e : new Error(String(e)));
            return;
          }
          requestAnimationFrame(frame);
        };
        requestAnimationFrame(frame);
      });
      const result = log.result!;
      const qualifies = !quit && setup.mode !== 'practice' && boardsOfRun(setup, result).length > 0 && result.overTick !== null;
      if (qualifies) {
        page.phase = 'submitting';
        msg('verifying the run…');
        try {
          const r = await client.submit({
            buildId: page.buildId ?? '',
            setup,
            ticks: pads.length,
            log: await encodeInputLog(pads),
            claim: { timeMs: result.timeMs, bestLapMs: result.bestLapMs, stuntScore: result.stuntScore },
          });
          log.submit = r;
          page.playerId = r.playerId;
          const first = r.boards[0];
          msg(
            r.boards
              .map((b) => {
                const info = boardInfo(boardKeyOf(b.board, setup));
                return `${info.title}: ${formatValue(info, b.value)}${b.improved ? ` (new best, rank ${(b.rank ?? 0) + 1})` : ` (best ${formatValue(info, b.best)})`}`;
              })
              .join('; '),
          );
          if (first) {
            const shown = boardKeyOf(first.board, setup);
            modeSel.value = shown.metric === 'stunt' ? 'stunt' : 'race';
            fillTracks();
            trackSel.value = String(shown.track);
            if (shown.direction) dirSel.value = shown.direction;
            if (shown.metric !== 'stunt') metricSel.value = shown.metric;
            await showBoard(first.board);
          }
        } catch (e) {
          const le = e instanceof LeaderboardError ? e : null;
          log.submit = { error: le?.code ?? String(e), status: le?.status ?? 0, body: le?.body ?? null };
          msg(`not posted: ${le ? `${le.code}: ${le.message}` : String(e)}`, true);
        }
      } else {
        msg(quit ? 'run quit: nothing posted' : setup.mode === 'practice' ? 'practice over' : 'the run did not finish: nothing posted');
      }
      page.phase = 'idle';
    } catch (e) {
      page.phase = 'error';
      page.error = e instanceof Error ? `${e.message}\n${e.stack}` : String(e);
      msg(String(e), true);
      console.error(e);
    } finally {
      if (ghostModule) app.destroyInstance(ghostModule);
      ghostCanvas.remove();
      if (module) {
        app.audioAttach(null);
        app.destroyInstance(module);
      }
      if (lastFrame) {
        canvas.replaceWith(lastFrame);
        runCanvas = lastFrame;
      }
      for (const id of ['lb-go']) $<HTMLButtonElement>(id).disabled = false;
      $<HTMLButtonElement>('lb-practice').disabled = modeSel.value !== 'race';
      $<HTMLButtonElement>('lb-quit').disabled = true;
      if (page.phase !== 'error') page.phase = 'idle';
    }
  }

  // ---- start
  try {
    const r = await fetch('build-id.json');
    page.buildId = r.ok ? ((await r.json()) as { buildId: string }).buildId : null;
    const lb = await client.boards();
    if (lb.buildId && page.buildId && lb.buildId !== page.buildId)
      msg(`this page is build ${page.buildId}; the lobby verifies build ${lb.buildId}: runs will not be posted`, true);
    await setName(identity.name).catch(() => undefined);
    await showBoard(selectedBoard().id);
    page.phase = 'idle';
    app.status('leaderboards: pick a board and race');
  } catch (e) {
    page.phase = 'error';
    page.error = String(e);
    msg(`the lobby's leaderboards are not reachable: ${String(e)}`, true);
  }
}

/** The board key of a board id the lobby answered with (the run's setup gives the track and direction). */
function boardKeyOf(id: string, setup: RunSetup): { metric: 'time' | 'lap' | 'stunt'; track: number; direction?: Direction } {
  if (id.startsWith('stunt.')) return { metric: 'stunt', track: setup.track };
  return { metric: id.startsWith('race-lap.') ? 'lap' : 'time', track: setup.track, direction: setup.direction };
}

