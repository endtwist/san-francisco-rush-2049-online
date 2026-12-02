/**
 * The match page's side of the net stats (../net-stats.ts): what the page reads for them each display frame (the frames on screen and
 * the cars in them, the clock, the link's path, the sound's queue), the overlay (F8, or ?RUSH_NETSTATS=1 to start with it shown), and
 * the record sent to the lobby at the race's end (?RUSH_NETSTATS_SEND=0: not sent).
 */
import { NetStats, type CarClass, type ShownCar } from '../net-stats.js';
import type { OnlineMatchRun } from '../online-match-run.js';
import type { StarTransport } from '../star-transport.js';

/** The app module's exports the net stats read (web/build.sh app). */
export interface NetStatsModule {
  HEAPU8: Uint8Array<ArrayBuffer>;
  _web_malloc(bytes: number): number;
  _web_free(p: number): void;
  _web_view_frame_clock?(outPtr: number): void;
  _web_frame_cars?(tick: number, outPtr: number): number;
  _web_view_car_state(outPtr: number): void;
}

/** web/shell/shell.js window.rushAudioStats */
interface AudioStatsGlobal {
  rushAudioStats?: { reports: number; queuedMs: number; queuedMaxMs: number; outputLatencyMs?: number; baseLatencyMs?: number; trims?: number; underruns?: number };
}

const LINK_EVERY_MS = 2000;
const OVERLAY_EVERY_FRAMES = 15;
/** A drone farther than this from the local car is out of the jitter measure (class 'far'). */
const NEAR_FT = 400;

export class MatchNetStats {
  readonly stats = new NetStats();
  private readonly buf: number;
  private overlay: HTMLPreElement | null = null;
  private readonly onKey: (e: KeyboardEvent) => void;
  private frames = 0;
  private lastFrameAt: number | null = null;
  private lastLinkAt = 0;
  private lastAudioReports = 0;
  private localCar = -1;

  constructor(
    private readonly m: NetStatsModule,
    private readonly run: OnlineMatchRun,
    private readonly transport: StarTransport | null,
    showOverlay: boolean,
  ) {
    this.buf = m._web_malloc(16 * 16);
    const session = run.net.session;
    session.observer = {
      inputArrived: (seat, tick, lead) => this.stats.inputArrived(seat, tick, lead),
      canonArrived: (tick, lag) => this.stats.canonArrived(tick, lag),
    };
    this.onKey = (e) => {
      if (e.key !== 'F8') return;
      e.preventDefault();
      this.setOverlay(!this.overlay);
    };
    window.addEventListener('keydown', this.onKey, { capture: true });
    if (showOverlay) this.setOverlay(true);
  }

  /** After a display frame: its step's result and costs, then the frame on screen. */
  afterFrame(nowMs: number, step: { simulated: number; rollback: number | null }, stepMs: number, drawMs: number, stalled: boolean): void {
    const run = this.run;
    const s = this.stats;
    const session = run.net.session;
    const cost = run.stepCost;
    const depth = step.rollback !== null && run.rollbacks.length ? run.rollbacks[run.rollbacks.length - 1].depth : null;
    s.frame({
      intervalMs: this.lastFrameAt === null ? 0 : nowMs - this.lastFrameAt,
      stepMs,
      drawMs,
      ticks: step.simulated,
      resimTicks: cost.resimTicks,
      resimMs: cost.resimMs,
      rollbackDepth: step.rollback !== null ? depth : null,
      stalled,
      behindTicks: session.tickNow(Date.now()) - run.timeline.simulatedTick,
    });
    this.lastFrameAt = nowMs;
    s.clock(session.clockOffsetMs);
    s.setInputDelay(session.cfg.inputDelay);
    this.readShownCars(nowMs);
    this.readAudio();
    if (nowMs - this.lastLinkAt >= LINK_EVERY_MS) {
      this.lastLinkAt = nowMs;
      this.readLink();
    }
    if (this.overlay && ++this.frames % OVERLAY_EVERY_FRAMES === 0) this.overlay.textContent = s.overlayLines().join('\n');
  }

  /** The cars where the frame on screen shows them: the two frames it blends (web_view_frame_clock) and their cars (web_frame_cars). */
  private readShownCars(nowMs: number) {
    const m = this.m;
    if (!m._web_view_frame_clock || !m._web_frame_cars) return;
    m._web_view_frame_clock(this.buf);
    const clock = new Float64Array(m.HEAPU8.buffer, this.buf, 4);
    const curTick = clock[0], prevTick = clock[1], factor = clock[2];
    if (curTick < 0) return;
    this.stats.shown(curTick, nowMs);
    if (this.localCar < 0 || this.frames % 60 === 0) {
      m._web_view_car_state(this.buf);
      this.localCar = new Int32Array(m.HEAPU8.buffer, this.buf, 1)[0];
    }
    const cur = this.carsAt(curTick);
    if (!cur) return;
    this.stats.blend(factor);
    const blend = factor < 1 && prevTick >= 0 ? this.carsAt(prevTick) : null;
    const shown: ShownCar[] = cur.map((c, i) => {
      const p = blend && blend[i] ? blend[i] : null;
      const at = (k: 'x' | 'y' | 'z') => (p ? p[k] + (c[k] - p[k]) * factor : c[k]);
      return { x: at('x'), y: at('y'), z: at('z'), cls: c.cls };
    });
    // the drones count only near the local car (in view): the game moves far drones on a coarser schedule, which nobody sees
    const local = shown.find((c) => c.cls === 'local');
    if (local)
      for (const c of shown)
        if (c.cls === 'ai' && Math.hypot(c.x - local.x, c.y - local.y, c.z - local.z) > NEAR_FT) c.cls = 'far';
    this.stats.cars(shown, nowMs);
  }

  private carsAt(tick: number): ShownCar[] | null {
    const m = this.m;
    const n = m._web_frame_cars!(tick, this.buf);
    if (n <= 0) return null;
    const f = new Float32Array(m.HEAPU8.buffer, this.buf, n * 4);
    const out: ShownCar[] = [];
    for (let i = 0; i < n; i++) {
      const kind = f[4 * i + 3];
      const cls: CarClass = i === this.localCar ? 'local' : kind === 2 ? 'remote' : 'ai';
      out.push({ x: f[4 * i], y: f[4 * i + 1], z: f[4 * i + 2], cls });
    }
    return out;
  }

  private readAudio() {
    const a = (window as unknown as AudioStatsGlobal).rushAudioStats;
    if (!a || a.reports === this.lastAudioReports) return;
    this.lastAudioReports = a.reports;
    this.stats.audioSample({ queuedMs: a.queuedMs, queuedMaxMs: a.queuedMaxMs, outputLatencyMs: a.outputLatencyMs,
                             baseLatencyMs: a.baseLatencyMs, trims: a.trims, underruns: a.underruns });
  }

  private readLink() {
    const t = this.transport;
    if (!t) return;
    const session = this.run.net.session;
    // a peer's one link is to the host; the host reports its link to the first other human seat
    const seat = session.role === 'host' ? t.remoteSeats()[0] : session.hostSeat;
    if (seat === undefined) return;
    t.linkPath(seat)
      .then((p) => {
        if (p) this.stats.linkSample({ seat, ...p });
      })
      .catch(() => undefined);
  }

  setOverlay(on: boolean) {
    if (on && !this.overlay) {
      const el = document.createElement('pre');
      el.className = 'rush-netstats';
      el.style.cssText =
        'position:fixed;left:8px;top:8px;margin:0;padding:6px 8px;z-index:20;pointer-events:none;' +
        'font:11px/1.35 ui-monospace,Menlo,Consolas,monospace;color:#d8ffd8;background:rgba(0,0,0,.62);border-radius:4px;white-space:pre';
      el.textContent = 'net stats (F8)';
      document.body.appendChild(el);
      this.overlay = el;
    } else if (!on && this.overlay) {
      this.overlay.remove();
      this.overlay = null;
    }
  }

  dispose() {
    window.removeEventListener('keydown', this.onKey, { capture: true });
    this.setOverlay(false);
    this.m._web_free(this.buf);
  }
}
