/**
 * One board run in the browser (web/README.md "Leaderboards"): a match instance of the app from the board's direct start
 * (online/lib/leaderboards/solo-run.ts), one tick per 60 Hz frame with the player's pad, and optionally a ghost: a second, hidden
 * instance replaying another run's log in lockstep, whose car pose the player's instance draws translucent (render/ghost_car.h).
 *
 * The run's input log is the pads up to the tick after which the run is over. Two pages run it:
 *   - the leaderboard page (leaderboard-page.ts), which stops at that tick;
 *   - the game's own records screens through the online page (records-run.ts), which plays on through the game's post-race screens
 *     (`postRace`: the result, the high-score entry, the top-5 table showing the online posting) until the game leaves them. Those
 *     ticks are not in the log: the lobby verifies the run up to its end.
 */
import type { RunResult, RunSetup } from '../../../../online/lib/leaderboards/boards.js';
import { SoloRun, type SoloModuleExports } from '../../../../online/lib/leaderboards/solo-run.js';

export type SoloModule = SoloModuleExports & {
  canvas: HTMLCanvasElement;
  _web_match_frame(wantHash: number): number;
  _web_capture_next(namePtr: number): void;
  _gcb_web_autopilot_stick(port: number): number;
  _gcb_web_ghost_models_drawn(): number;
  _gcb_web_solo_phase(out: number): void;
};

/** web/shell/shell.js window.RushApp (the part a run uses) */
export interface SoloApp {
  sizeCanvas(canvas: HTMLCanvasElement): void;
  firstCanvas: HTMLCanvasElement;
  createInstance(opts: {
    canvas: HTMLCanvasElement;
    env?: Record<string, string>;
    label?: string;
    pak?: boolean;
    inheritSettings?: boolean;
  }): Promise<SoloModule>;
  destroyInstance(m: SoloModule): void;
  pollGamepad(m: SoloModule): void;
  audioAttach(m: SoloModule | null): void;
  audioPump(m: SoloModule): void;
  audioContextStart(): Promise<void>;
  status(text: string): void;
}

/** The game states of a race (references/race-rules.md "Race states"): set-up .. its own post-race routine. */
const RACE_STATES = 0x03fc0000;

export interface SoloGhost {
  setup: RunSetup;
  pads: Uint32Array;
}

export interface SoloSessionOptions {
  setup: RunSetup;
  ghost: SoloGhost | null;
  /** The player's pad for the next tick of the run. */
  pad(m: SoloModule): number;
  /** N ticks a display frame instead of the 60 Hz clock (a fast test run); 0: the clock. */
  fastTicks: number;
  /** Polled every frame: the player quit the run. */
  quit(): boolean;
  /** Play on after the run's end through the game's post-race screens, until the game leaves its race states. */
  postRace?: {
    /** The pad of the post-race screens (not in the log). */
    pad(m: SoloModule, phase: { state: number; resultsMode: number }): number;
    /** At most this many ticks (then the session ends anyway). */
    maxTicks: number;
    /** Called once, at the run's end, before the post-race screens (the run's result: the page posts it now). */
    onRunOver(result: RunResult, pads: number[]): void;
  };
  /** The instance is made (before its first tick): the page installs what it serves it. */
  onInstance?(m: SoloModule): void;
  /** Every tick of the run (t from 0), after it: the player's and the ghost's poses. */
  onTick?(t: number, m: SoloModule, run: SoloRun, ghostPose: Float32Array | null): void;
  /** Every display frame. */
  onFrame?(m: SoloModule): void;
  /** Keep the run's last frame on screen in place of its canvas (the leaderboard page); else the canvas goes. */
  keepLastFrame: boolean;
}

export interface SoloSessionResult {
  pads: number[];
  result: RunResult;
  quit: boolean;
  /** Per display frame: the player's ticks with the drawing, and the ghost instance's ticks alone (ms). */
  frameWorkMs: number[];
  ghostMs: number[];
  ghostModelsDrawn: number;
  /** Ticks played after the run's end (the post-race screens). */
  postRaceTicks: number;
  /** The post-race screen modes seen (results_screen_mode: 3 the high-score entry, 5 the top-5 table). */
  postRaceModes: number[];
  /** The still of the last frame, when keepLastFrame. */
  lastFrame: HTMLCanvasElement | null;
}

/** Run one board run to its end (and on through the post-race screens when asked). The instances are gone when it resolves. */
export async function runSoloSession(app: SoloApp, opts: SoloSessionOptions): Promise<SoloSessionResult> {
  let module: SoloModule | null = null;
  let ghostModule: SoloModule | null = null;
  const ghostCanvas = document.createElement('canvas');
  // every run draws on a canvas of its own: a dropped instance loses its WebGL context, and a canvas keeps a lost context
  const canvas = document.createElement('canvas');
  canvas.className = app.firstCanvas.className;
  canvas.tabIndex = 0;
  canvas.width = app.firstCanvas.width;
  canvas.height = app.firstCanvas.height;
  app.sizeCanvas(canvas);
  canvas.oncontextmenu = (e) => e.preventDefault();
  const firstDisplay = app.firstCanvas.style.display;
  // an instance's SDL window sizes "#canvas", which can be the first canvas (the screens' instance's) rather than its own: the ghost
  // instance's canvas is the first canvas's size, and the first canvas's size is put back after the run
  const firstSize = [app.firstCanvas.width, app.firstCanvas.height];
  app.firstCanvas.style.display = 'none';
  app.firstCanvas.after(canvas);
  const out: SoloSessionResult = {
    pads: [],
    result: { overTick: null, timeMs: -1, bestLapMs: -1, laps: 0, stuntScore: 0 },
    quit: false,
    frameWorkMs: [],
    ghostMs: [],
    ghostModelsDrawn: 0,
    postRaceTicks: 0,
    postRaceModes: [],
    lastFrame: null,
  };
  try {
    module = await app.createInstance({ canvas, env: { RUSH_MATCH_INSTANCE: '1' }, label: 'run', pak: false, inheritSettings: false });
    opts.onInstance?.(module);
    const run = new SoloRun(module, opts.setup, { resources: '/res' });
    let ghost: { run: SoloRun; pads: Uint32Array; t: number } | null = null;
    if (opts.ghost) {
      ghostCanvas.width = firstSize[0];
      ghostCanvas.height = firstSize[1];
      ghostCanvas.style.display = 'none';
      document.body.append(ghostCanvas);
      ghostModule = await app.createInstance({ canvas: ghostCanvas, env: { RUSH_MATCH_INSTANCE: '1' }, label: 'ghost', pak: false, inheritSettings: false });
      ghost = { run: new SoloRun(ghostModule, opts.ghost.setup, { resources: '/res', frameRecording: false }), pads: opts.ghost.pads, t: 0 };
    }
    app.audioAttach(module);
    void app.audioContextStart();
    canvas.focus();
    const phaseBuf = module._malloc(8);
    const phaseOf = (m: SoloModule) => {
      m._gcb_web_solo_phase(phaseBuf);
      const p = new Int32Array(m.memory.buffer, phaseBuf, 2);
      return { state: p[0] >>> 0, resultsMode: p[1] };
    };
    const t0 = performance.now();
    let over = false;
    let ticks = 0; // every tick simulated, the post-race ones included (the clock's count)
    await new Promise<void>((resolve, reject) => {
      const frame = () => {
        try {
          const m = module!;
          app.pollGamepad(m);
          const f0 = performance.now();
          const due = Math.floor(((f0 - t0) * 60) / 1000) + 1;
          const want = opts.fastTicks > 0 ? opts.fastTicks : Math.max(0, Math.min(4, due - ticks));
          let ghostMs = 0;
          let done = false;
          for (let k = 0; k < want && !done; k++) {
            m._gcb_web_frame_recording(k >= want - 2 ? 1 : 0); // only the frame shown is built
            if (!over) {
              const t = out.pads.length;
              let ghostPose: Float32Array | null = null;
              if (ghost) {
                const g0 = performance.now();
                if (ghost.t < ghost.pads.length) ghost.run.advance(ghost.pads[ghost.t++]);
                ghostPose = ghost.run.pose();
                run.setGhost(ghostPose);
                ghostMs += performance.now() - g0;
              }
              const p = opts.pad(m);
              out.pads.push(p);
              over = run.advance(p);
              opts.onTick?.(t, m, run, ghostPose);
              if (over) {
                out.result = run.result();
                if (!opts.postRace) done = true;
                else opts.postRace.onRunOver(out.result, out.pads.slice());
              }
            } else {
              // the post-race screens: the game's own, ticked with the post-race pad; not in the log
              const phase = phaseOf(m);
              if (phase.resultsMode && out.postRaceModes[out.postRaceModes.length - 1] !== phase.resultsMode)
                out.postRaceModes.push(phase.resultsMode);
              run.advance(opts.postRace!.pad(m, phase));
              out.postRaceTicks++;
              const left = (phaseOf(m).state & RACE_STATES) === 0 || (phaseOf(m).state === 0x800000 && out.postRaceModes.includes(5));
              if (left || out.postRaceTicks >= opts.postRace!.maxTicks) done = true;
            }
            ticks++;
          }
          m._web_match_frame(0);
          app.audioPump(m);
          opts.onFrame?.(m);
          if (want > 0) {
            out.frameWorkMs.push(performance.now() - f0 - ghostMs);
            if (ghost) out.ghostMs.push(ghostMs);
          }
          if (ticks % 60 === 0) app.status(`run: tick ${ticks}${ghost ? `, ghost tick ${ghost.t}` : ''}`);
          out.quit = !over && opts.quit();
          if (done || out.quit) {
            if (opts.keepLastFrame) {
              // the last frame, kept on screen once the instance (and its WebGL context) is gone
              const still = document.createElement('canvas');
              still.width = canvas.width;
              still.height = canvas.height;
              still.className = canvas.className;
              app.sizeCanvas(still);
              still.getContext('2d')?.drawImage(canvas, 0, 0);
              out.lastFrame = still;
            }
            if (!over) out.result = run.result();
            out.ghostModelsDrawn = m._gcb_web_ghost_models_drawn();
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
    return out;
  } finally {
    if (ghostModule) app.destroyInstance(ghostModule);
    ghostCanvas.remove();
    if (module) {
      app.audioAttach(null);
      app.destroyInstance(module);
    }
    if (out.lastFrame) canvas.replaceWith(out.lastFrame);
    else {
      canvas.remove();
      app.firstCanvas.style.display = firstDisplay;
    }
    if (app.firstCanvas.width !== firstSize[0] || app.firstCanvas.height !== firstSize[1]) {
      console.warn(`[run] the first canvas was resized to ${app.firstCanvas.width}x${app.firstCanvas.height}: put back`);
      app.firstCanvas.width = firstSize[0];
      app.firstCanvas.height = firstSize[1];
      app.sizeCanvas(app.firstCanvas);
    }
  }
}
