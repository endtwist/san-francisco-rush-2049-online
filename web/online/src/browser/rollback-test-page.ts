/**
 * The rollback test of the browser app (web/shell/index.html?RUSH_ROLLBACK_TEST=1; web/test/rollback_browser.mjs).
 *
 * One match instance of the app runs a solo race from the canonical start, one tick per display frame, the local car
 * on the drone pilot. With RUSH_ROLLBACK_EVERY=N, every N ticks the game goes back RUSH_ROLLBACK_DEPTH ticks and
 * simulates them again with the same inputs, as a real rollback does. After every display frame the page records the
 * drawn pixels' hash (web_match_frame) and the mixer's output stream is hashed as it is pulled (RUSH_AUDIO_CAPTURE).
 *
 * A run with rollbacks must draw the same pixels at every tick and pull the same audio as a run without: a rollback
 * restores the game's state only, never the renderer's, SDL's or the audio output's (web/tools/host_statics.py). With
 * RUSH_ROLLBACK_EXCLUDE_HOST=0 the snapshots keep the host's statics, the control that shows what that exclusion is for.
 * Every draw is also checked to leave the hashed state as it was (the state hash before and after web_match_frame): a page draws
 * at its own times, so a draw that wrote a hashed byte would split two peers (drawWrites, firstDrawWriteTick).
 * window.rushRollbackTest holds the results.
 */
import { OnlineSeatKind, emptyMatch, emptySeat } from '../online-types.js';
import { encodeMatch, MATCH_SIZE } from '../state-layout.js';
import { LinearMemorySnapshots, WasmGameTimeline } from '../wasm-game-timeline.js';
import type { OnlineMatchModule } from '../online-match-run.js';
import { autopilotPad } from './local-pad.js';

interface App {
  settings: Record<string, string>;
  status(text: string): void;
  firstCanvas: HTMLCanvasElement;
  createInstance(opts: {
    canvas: HTMLCanvasElement;
    env?: Record<string, string>;
    label?: string;
    pak?: boolean;
    inheritSettings?: boolean;
  }): Promise<
    OnlineMatchModule & {
      HEAPU8: Uint8Array<ArrayBuffer>;
      _web_malloc(n: number): number;
      _web_free(p: number): void;
      _web_match_frame(wantHash: number): number;
      _web_snapshot_exclude(p: number, n: number): number;
    }
  >;
  audioAttach(m: unknown): void;
  audioPump(m: unknown): void;
}

interface TestState {
  done: boolean;
  error: string | null;
  ticks: number;
  rollbacks: number;
  resimulated: number;
  pixelHashes: number[];
  stateHashes: Record<string, string>;
  finalFrame: string | null;
  excludeHost: boolean;
  snapshotRanges: number;
  snapshotBytes: number;
  /** Milliseconds spent in the game's ticks (advance, its snapshot saves and hashes included), and in drawing. */
  tickMs: number;
  drawMs: number;
  /** The draws after which the state hash differed from the one before it, and the tick of the first. */
  drawWrites: number;
  firstDrawWriteTick: number;
}

export async function startRollbackTest(app: App): Promise<void> {
  const s = app.settings;
  const ticks = Number(s.RUSH_ROLLBACK_TICKS || 900);
  const every = Number(s.RUSH_ROLLBACK_EVERY || 0);
  const depth = Number(s.RUSH_ROLLBACK_DEPTH || 8);
  const excludeHost = s.RUSH_ROLLBACK_EXCLUDE_HOST !== '0';
  const out: TestState = {
    done: false,
    error: null,
    ticks: 0,
    rollbacks: 0,
    resimulated: 0,
    pixelHashes: [],
    stateHashes: {},
    finalFrame: null,
    excludeHost,
    snapshotRanges: 0,
    snapshotBytes: 0,
    tickMs: 0,
    drawMs: 0,
    drawWrites: 0,
    firstDrawWriteTick: -1,
  };
  (window as unknown as { rushRollbackTest: TestState }).rushRollbackTest = out;
  try {
    // RUSH_ROLLBACK_MATCH_ENV=K=V;K2=V2: more environment for the match instance (web/test/env_hash_browser.mjs: peers' environments
    // differ, their sim state must not)
    const matchEnv: Record<string, string> = { RUSH_MATCH_INSTANCE: '1' };
    for (const kv of (s.RUSH_ROLLBACK_MATCH_ENV || '').split(';')) {
      const eq = kv.indexOf('=');
      if (eq > 0) matchEnv[kv.slice(0, eq)] = kv.slice(eq + 1);
    }
    const m = await app.createInstance({
      canvas: app.firstCanvas,
      env: matchEnv,
      label: 'match',
      pak: false,
      inheritSettings: false,
    });
    (window as unknown as { rushMatchModule: unknown }).rushMatchModule = m;   // for a test's own probes of the state
    if (excludeHost) {
      const j = (await (await fetch('rush2049.host_statics.json')).json()) as { ranges: [number, number][] };
      const p = m._web_malloc(j.ranges.length * 8);
      new Uint32Array(m.HEAPU8.buffer, p, j.ranges.length * 2).set(j.ranges.flat());
      m._web_snapshot_exclude(p, j.ranges.length);
      m._web_free(p);
    }
    const snapshotEvery = Number(s.RUSH_SNAPSHOT_EVERY || 5);   // not `every`: that is the rollback interval (0 = the control run)
    const snapshots = new LinearMemorySnapshots(m, LinearMemorySnapshots.ringFor(10, snapshotEvery), snapshotEvery);
    m.rushSnapshotImports = snapshots.imports();
    const timeline = new WasmGameTimeline(m, () => 0);
    timeline.snapshots = snapshots;
    const liveHashAt = m._web_malloc(8);
    const liveHash = () => {
      m._gcb_web_live_hash!(liveHashAt);
      return new BigUint64Array(m.HEAPU8.buffer, liveHashAt, 1)[0];
    };
    // a solo race: TRACK 1, one lap, one human seat
    const match = emptyMatch();
    Object.assign(match, { valid: 1, match_id: 'rollback-test', race_no: 1, mode: 0, track: 0, laps: 1, seed: 2049 });
    const players = Number(s.RUSH_ROLLBACK_PLAYERS || 1);   // 2: a second human seat, its pad neutral
    Object.assign(match, { seat_count: players, host_seat: 0, your_seat: 0, input_delay: 0 });
    match.seats[0] = { ...emptySeat(OnlineSeatKind.HUMAN), name: 'SOLO', car: 2, is_host: 1, is_you: 1 };
    for (let k = 1; k < players; k++) match.seats[k] = { ...emptySeat(OnlineSeatKind.HUMAN), name: `P${k}`, car: (2 + k) % 13 };
    // RUSH_ROLLBACK_EVENTS=1: seat 1 is taken over at tick 100 and parked at 250, back at 400 (with 3 or more players)
    const withEvents = s.RUSH_ROLLBACK_EVENTS === '1' && players > 2;
    const events = (t: number) =>
      !withEvents ? [] : t === 100 ? [{ type: 1, seat: 2 }] : t === 250 ? [{ type: 3, seat: 1 }] : t === 400 ? [{ type: 2, seat: 2 }, { type: 2, seat: 1 }] : [];
    const matchPtr = m._malloc(MATCH_SIZE);
    m.HEAPU8.set(encodeMatch(match), matchPtr);
    const res = m._malloc(8);
    m.HEAPU8.set([...new TextEncoder().encode('/res'), 0], res);
    const rc = m._gcb_web_match_begin_online(res, matchPtr);
    if (rc !== 0) throw new Error(`the canonical start failed (${rc})`);
    const ranges = snapshots.ranges();
    out.snapshotRanges = ranges.length;
    out.snapshotBytes = ranges.reduce((a, [lo, hi]) => a + hi - lo, 0);
    app.audioAttach(m);
    if (s.RUSH_FRAME_RECORDING === '0') m._gcb_web_frame_recording(0);   // a cost measurement: the ticks without their frames
    const inputs: number[] = [];
    const advance = (t: number) => {
      const t0 = performance.now();
      const seats = Array.from({ length: players }, (_, k) => (k === 0 ? inputs[t] : 0x8000 * 65536));
      timeline.advance({ tick: t, inputs: seats, events: events(t) } as never);
      out.tickMs += performance.now() - t0;
    };

    const frame = () => {
      try {
        const t = timeline.simulatedTick + 1;
        inputs[t] = autopilotPad(m._gcb_web_autopilot_stick(0));
        advance(t);
        const deep = s.RUSH_ROLLBACK_DEEP === '1' && (t === 600 || t === 750);   // past every kept tick: back to the start
        if (every > 0 && deep) {
          timeline.rollbackTo(t === 600 ? 3 : 520);
          const from = timeline.simulatedTick + 1;
          for (let k = from; k <= t; k++) advance(k);
          out.rollbacks++;
          out.resimulated += t - from + 1;
        } else if (every > 0 && t >= depth && t % every === 0) {
          timeline.rollbackTo(t - depth + 1);   // or to the newest kept tick before it (snapshots of every 4th tick)
          const from = timeline.simulatedTick + 1;
          for (let k = from; k <= t; k++) advance(k);
          out.rollbacks++;
          out.resimulated += t - from + 1;
        }
        if (t % 30 === 0) out.stateHashes[String(t)] = timeline.stateHash(t).toString(16);
        const beforeDraw = liveHash();
        const d0 = performance.now();
        out.pixelHashes.push(m._web_match_frame(1) >>> 0);
        out.drawMs += performance.now() - d0;
        if (liveHash() !== beforeDraw && out.drawWrites++ === 0) out.firstDrawWriteTick = t;
        app.audioPump(m);
        out.ticks = t + 1;
        if (t % 60 === 0) app.status(`rollback test: tick ${t}, rollbacks ${out.rollbacks}`);
        if (out.ticks >= ticks) {
          out.finalFrame = app.firstCanvas.toDataURL('image/png');
          out.done = true;
          return;
        }
      } catch (e) {
        out.error = e instanceof Error ? `${e.message}\n${e.stack}` : String(e);
        out.done = true;
        return;
      }
      requestAnimationFrame(frame);
    };
    requestAnimationFrame(frame);
  } catch (e) {
    out.error = e instanceof Error ? `${e.message}\n${e.stack}` : String(e);
    out.done = true;
  }
}
