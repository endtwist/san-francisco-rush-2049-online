/**
 * The browser app's online path, below the page: sparse snapshots (a rollback between kept ticks), the link
 * conditioner (the end-to-end test's latency and jitter), and the ONLINE screens' port over a module's memory.
 */
import { describe, expect, it } from 'vitest';
import { fakePad } from '../../../online/test/sim/fake-game.js';
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { LinearMemorySnapshots, WasmGameTimeline } from '../src/wasm-game-timeline.js';
import { LinkConditioner } from '../src/link-conditioner.js';
import { WasmScreensPort, LayoutMismatchError, type ScreensModuleExports } from '../src/wasm-screens-port.js';
import { ACTION_SIZE, MATCH_SIZE, RESULTS_SIZE, STATE_SIZE, decodeState, encodeAction } from '../src/state-layout.js';
import { OnlineActionKind, emptyAction, emptyState } from '../src/online-types.js';
import { MockMatchModule } from './mock-match-module.js';

const ticks = (tick: number): TickInputs => ({
  tick,
  canonical: true,
  inputs: [fakePad(0, tick), fakePad(1, tick), 0, 0],
  events: [],
});

describe('sparse snapshots (every Nth tick kept)', () => {
  function setup(every: number) {
    const module = new MockMatchModule();
    const snapshots = new LinearMemorySnapshots(module, 4, every);
    module.link(snapshots.imports());
    const game = new WasmGameTimeline(module, () => 0);
    game.snapshots = snapshots;
    game.begin({ venue: 0, car: 0, players: 2, seed: 7 });
    return { game, snapshots };
  }
  const run = (game: WasmGameTimeline, to: number) => {
    for (let t = game.simulatedTick + 1; t <= to; t++) game.advance(ticks(t));
  };

  it('keeps only every Nth tick, in a ring of four', () => {
    const { game, snapshots } = setup(5);
    run(game, 37);
    expect(snapshots.keptAtOrBefore(37)).toBe(35);
    expect(snapshots.keptAtOrBefore(34)).toBe(30);
    expect(snapshots.keptAtOrBefore(19)).toBe(-1); // 15 and before left the ring: the start remains
  });

  it('a rollback between kept ticks goes back to the newest kept one before it; the same inputs give the same hashes', () => {
    const { game } = setup(5);
    run(game, 61);
    const h60 = game.stateHash(60);
    game.rollbackTo(58); // the state after 57 is not kept: back to the state after 55
    expect(game.simulatedTick).toBe(55);
    run(game, 61);
    expect(game.stateHash(60)).toBe(h60);
  });

  it('a rollback before every kept tick of the ring goes back to the start, which is always kept', () => {
    const { game } = setup(5);
    run(game, 80);
    const h60 = game.stateHash(60);
    game.rollbackTo(3);
    expect(game.simulatedTick).toBe(-1);
    run(game, 80);
    expect(game.stateHash(60)).toBe(h60);
  });
});

describe('LinkConditioner', () => {
  it('holds every datagram for the delay plus jitter on each hop, the sender\'s hold off its own thread, and drops the share it is told to', () => {
    let now = 1000;
    const timers: { fn: () => void; ms: number }[] = [];
    const scheduler = { setTimeout: (fn: () => void, ms: number) => timers.push({ fn, ms }) };
    const wire: Uint8Array[] = [];
    const got: number[] = [];
    const conditions = { delayMs: 40, jitterMs: 30, loss: 0.25 };
    const a = new LinkConditioner({ ...conditions, seed: 9 }, { send: (_seat, b) => void wire.push(b) }, () => {}, scheduler, () => now);
    const b = new LinkConditioner({ ...conditions, seed: 10 }, { send: () => {} }, (_seat, d) => got.push(d[0]), scheduler, () => now);
    for (let i = 0; i < 400; i++) a.send(1, new Uint8Array([i & 255]));
    expect(timers).toEqual([]); // the sender holds nothing on its own page: the datagrams leave at once, stamped
    expect(wire.length + a.dropped).toBe(400);
    expect(a.dropped).toBeGreaterThan(60);
    expect(a.dropped).toBeLessThan(140);
    for (const d of wire) b.deliver(0, d);   // they arrive at once (a local link)
    expect(got).toEqual([]);
    expect(timers.every((t) => t.ms >= 80 && t.ms < 140)).toBe(true);   // both hops' holds
    for (const t of timers) t.fn();
    expect(got.length).toBe(b.delivered);
    expect(got.length + b.dropped).toBe(wire.length);
    // a receiver busy past a datagram's due time takes it at once when it gets to it
    timers.length = 0;
    const late: Uint8Array[] = [];
    const c = new LinkConditioner({ delayMs: 40, jitterMs: 0, loss: 0 }, { send: (_seat, d) => void late.push(d) }, () => {}, scheduler, () => now);
    c.send(1, new Uint8Array([7]));
    now += 500;
    const before = got.length;
    b.deliver(0, late[0]);
    expect(got.length === before + 1 || b.dropped > 0).toBe(true);
    expect(timers).toEqual([]);
  });
});

/** A module memory with the screens' exports, as web/src/web_online.c behaves. */
function fakeScreensModule(sizes = [STATE_SIZE, ACTION_SIZE, MATCH_SIZE, RESULTS_SIZE]) {
  const heap = new Uint8Array(1 << 20);
  let top = 4096;
  const published: Uint8Array[] = [];
  const actions: Uint8Array[] = [];
  let match: Uint8Array | null = null;
  const m: ScreensModuleExports & { opens: number; published: Uint8Array[]; post(a: Uint8Array): void; endCountdown(b: Uint8Array): void } = {
    HEAPU8: heap,
    _web_malloc: (n) => {
      const p = top;
      top += (n + 15) & ~15;
      return p;
    },
    _web_free: () => undefined,
    _web_online_publish: (p) => void published.push(heap.slice(p, p + STATE_SIZE)),
    _web_online_take_action: (p) => {
      const a = actions.shift();
      if (!a) return 0;
      heap.set(a, p);
      return 1;
    },
    _web_online_match_pending: (p) => {
      if (!match) return 0;
      heap.set(match, p);
      match = null;
      return 1;
    },
    _web_online_record_size: (w) => sizes[w] ?? -1,
    _web_online_open_screens: () => void (m.opens += 1),
    opens: 0,
    published,
    post: (a) => void actions.push(a),
    endCountdown: (b) => (match = b),
  };
  return m;
}

describe('WasmScreensPort', () => {
  it('publishes states in the C layout and takes the posted actions in order', () => {
    const m = fakeScreensModule();
    const port = new WasmScreensPort(m);
    const state = emptyState();
    state.player_name = 'P0AB';
    state.status = 'ROOM IS FULL';
    port.publish(state);
    expect(decodeState(m.published[0]).player_name).toBe('P0AB');
    expect(decodeState(m.published[0]).status).toBe('ROOM IS FULL');
    const ready = { ...emptyAction(OnlineActionKind.READY), value: 1 };
    m.post(encodeAction({ ...emptyAction(OnlineActionKind.SET_NAME), text: 'P0AB' }));
    m.post(encodeAction(ready));
    const taken = port.takeActions();
    expect(taken.map((a) => a.kind)).toEqual([OnlineActionKind.SET_NAME, OnlineActionKind.READY]);
    expect(taken[0].text).toBe('P0AB');
    expect(port.takeActions()).toEqual([]);
  });

  it('hands over the countdown end once', () => {
    const m = fakeScreensModule();
    const port = new WasmScreensPort(m);
    const bytes = new Uint8Array(MATCH_SIZE).fill(7);
    expect(port.takeMatchStart()).toBeNull();
    m.endCountdown(bytes);
    expect(port.takeMatchStart()).toEqual(bytes);
    expect(port.takeMatchStart()).toBeNull();
  });

  it('asks the module to open the ONLINE screens (a room link)', () => {
    const m = fakeScreensModule();
    const port = new WasmScreensPort(m);
    port.openScreens();
    expect(m.opens).toBe(1);
  });

  it('refuses a module whose records have another size', () => {
    expect(() => new WasmScreensPort(fakeScreensModule([STATE_SIZE + 4, ACTION_SIZE, MATCH_SIZE, RESULTS_SIZE]))).toThrow(
      LayoutMismatchError,
    );
  });
});
