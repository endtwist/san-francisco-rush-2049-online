import { describe, expect, it } from 'vitest';
import { fakePad } from '../../../online/test/sim/fake-game.js';
import type { MatchRequest } from '../src/lobby-client.js';
import { OnlineMatchRun, type OnlineMatchModule } from '../src/online-match-run.js';
import { MATCH_SIZE } from '../src/state-layout.js';
import type { SnapshotImports } from '../src/wasm-game-timeline.js';
import { MockMatchModule } from './mock-match-module.js';

/** The mock module with the online page's exports: the start from an OnlineMatch, the frame recording switch. */
class MockOnlineModule extends MockMatchModule implements OnlineMatchModule {
  rushSnapshotImports?: SnapshotImports;
  recording = true;
  /** The ticks simulated with frame recording on, in order. */
  readonly recordedTicks: number[] = [];

  _gcb_web_match_begin_online(res: number, _onlineMatch: number): number {
    this.link(this.rushSnapshotImports!);
    return this._gcb_web_match_begin(res, 0, 2, 3, 0x2049, 60, 30);
  }
  _gcb_web_match_results(): number {
    return 0;
  }
  _gcb_web_frame_recording(on: number): void {
    this.recording = on !== 0;
  }
  _gcb_web_autopilot_stick(): number {
    return 0;
  }
  override _gcb_match_advance(p: number): number {
    const rc = super._gcb_match_advance(p);
    if (rc === 0 && this.recording) this.recordedTicks.push(this._gcb_match_simulated_tick());
    return rc;
  }
}

const request = {
  matchId: 'm-run',
  roomId: 'r',
  raceNo: 1,
  seatCount: 4,
  seats: [
    { seat: 0, kind: 'human' as const },
    { seat: 1, kind: 'human' as const },
    { seat: 2, kind: 'human' as const },
    { seat: 3, kind: 'ai' as const },
  ],
  hostSeat: 0,
  migrationOrder: [0, 1, 2],
  aiTakeover: true,
  startAt: 500,
  startTick: 0,
  inputDelay: 2,
} as unknown as MatchRequest;

describe('OnlineMatchRun', () => {
  it('keeps the newest canonical tick of each step, spreads rollbacks over frames, and the peers agree on every hash', () => {
    const seats = [0, 1, 2];
    let now = 0;
    const wire: { at: number; from: number; to: number; bytes: Uint8Array }[] = [];
    const modules = seats.map(() => new MockOnlineModule());
    const padTick = seats.map(() => 0);
    const runs = seats.map(
      (s) =>
        new OnlineMatchRun({
          module: modules[s],
          request,
          onlineMatch: new Uint8Array(MATCH_SIZE),
          seat: s,
          serverOffsetMs: 0,
          localPad: () => fakePad(s, padTick[s]),
          maxTicksPerStep: 4,
          maxTicksWithFrame: 2,
          transport: { send: (to, bytes) => void wire.push({ at: now + 70, from: s, to, bytes }) },
        }),
    );
    for (const r of runs) {
      r.begin();
      r.startSession(now);
    }
    let maxSimulated = 0;
    for (let frame = 0; frame < 900; frame++) {
      now += 1000 / 60;
      for (let i = 0; i < wire.length;) {
        const p = wire[i];
        if (p.at <= now) {
          wire.splice(i, 1);
          runs[p.to].receive(p.from, p.bytes, now);
        } else i++;
      }
      for (const s of seats) {
        padTick[s] = Math.max(0, runs[s].net.session.currentTick(now));
        const r = runs[s].step(now);
        maxSimulated = Math.max(maxSimulated, r.simulated);
        expect(r.notices.filter((n) => n.type === 'desync')).toEqual([]);
      }
    }
    expect(maxSimulated).toBeLessThanOrEqual(4);
    // rollbacks deeper than the ticks per step: spread over frames
    expect(Math.max(...runs.flatMap((r) => r.rollbacks.map((b) => b.depth)))).toBeGreaterThan(4);
    for (const r of runs) {
      expect(r.rollbacks.length).toBeGreaterThan(10);
      // far fewer states kept than ticks simulated (every 5th tick kept about a fifth of them)
      expect(r.snapshots.saves).toBeLessThan(r.ticksSimulated / 5);
    }
    // the frames recorded never go back before the one on screen
    for (const m of modules) {
      let shown = -1;
      for (const t of m.recordedTicks) {
        expect(t).toBeGreaterThanOrEqual(shown - 1);
        shown = Math.max(shown, t);
      }
    }
    const common = [...runs[0].hashes.keys()].filter((t) => runs.every((r) => r.hashes.has(t)));
    expect(common.length).toBeGreaterThan(10);
    for (const t of common)
      for (const r of runs.slice(1)) expect(r.hashes.get(t)).toBe(runs[0].hashes.get(t));
  });
});
