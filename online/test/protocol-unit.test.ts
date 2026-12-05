import { describe, expect, it } from 'vitest';
import {
  BUTTON_MASK,
  CanonLog,
  ClockSync,
  EV_AI_TAKEOVER,
  EV_HOST_CHANGE,
  EV_HUMAN_RETURN,
  HostTimeline,
  MSG_CANON,
  MSG_HASH,
  MSG_HELLO,
  MSG_INPUT,
  MSG_PING,
  MSG_PONG,
  MSG_VERDICT,
  NetSession,
  PROTOCOL_VERSION,
  Predictor,
  STICK_LIMIT,
  VersionError,
  WireError,
  buildMigrationOrder,
  canonSize,
  decode,
  encode,
  fnv1a64,
  isValidInput,
  nextHostCandidate,
  nextSeatAfter,
  outranks,
  packInput,
  tallyVotes,
  unpackInput,
  type CanonTick,
  type MatchInfo,
  type Msg,
  type SeatKind,
} from '../lib/protocol/index.js';
import { TICK_MS } from '../lib/protocol/types.js';

const H = (n: number): SeatKind[] => Array.from({ length: n }, () => 'human');

describe('inputs', () => {
  it('packs and unpacks buttons and signed stick values', () => {
    for (const [b, x, y] of [
      [0, 0, 0],
      [BUTTON_MASK, -80, 80],
      [0x12345, 5, -5],
      [1, -128, 127],
    ]) {
      expect(unpackInput(packInput(b, x, y))).toEqual({ buttons: b, x, y });
    }
  });
  it('rejects unknown button bits and impossible sticks', () => {
    expect(isValidInput(packInput(BUTTON_MASK, STICK_LIMIT, -STICK_LIMIT))).toBe(true);
    expect(isValidInput(packInput(1 << 19, 0, 0))).toBe(false);
    expect(isValidInput(packInput(0, STICK_LIMIT + 1, 0))).toBe(false);
    expect(isValidInput(-1)).toBe(false);
    expect(isValidInput(1.5)).toBe(false);
  });
});

describe('wire format', () => {
  const tick = (t: number, n: number): CanonTick => ({
    tick: t,
    inputs: Array.from({ length: n }, (_, s) => packInput(s * 3 + t, s - 8, 8 - s)),
    substituted: 0b101,
    events: [],
  });
  const msgs: Msg[] = [
    {
      t: MSG_INPUT,
      seat: 3,
      epoch: 2,
      lag: 2.25,
      next: 100,
      first: 101,
      inputs: [packInput(7, 1, -1), packInput(0, 0, 0)],
    },
    {
      t: MSG_CANON,
      epoch: 1,
      base: 7,
      clock: { anchorClock: 1e12 + 0.25, anchorTick: 1234.5, rate: 0.97 },
      seatCount: 16,
      ticks: [
        tick(10, 16),
        {
          ...tick(11, 16),
          events: [
            { type: EV_AI_TAKEOVER, seat: 4 },
            { type: EV_HOST_CHANGE, seat: 1 },
          ],
        },
      ],
    },
    { t: MSG_HELLO, seat: 15, epoch: 65535, next: 0 },
    { t: MSG_HASH, seat: 2, tick: 900, hash: 0xdeadbeef01234567n },
    {
      t: MSG_VERDICT,
      epoch: 3,
      tick: 30,
      votes: [
        { seat: 0, hash: 1n },
        { seat: 5, hash: (1n << 64n) - 1n },
      ],
    },
    { t: MSG_PING, seq: 9, t0: 1234.5 },
    { t: MSG_PONG, seq: 9, t0: -1.25, hostClock: 1e12 + 0.5 },
  ];
  it('round-trips every message type', () => {
    for (const m of msgs) {
      const b = encode(m);
      expect(b[0]).toBe(PROTOCOL_VERSION);
      expect(decode(b)).toEqual(m);
    }
  });
  it('rejects other versions, truncation, trailing bytes and bad seats', () => {
    const b = encode(msgs[0]);
    const v = b.slice();
    v[0] = 99;
    expect(() => decode(v)).toThrow(VersionError);
    expect(() => decode(v)).toThrow(WireError);
    expect(() => decode(b.slice(0, b.length - 1))).toThrow(WireError);
    expect(() => decode(new Uint8Array([...b, 0]))).toThrow(WireError);
    const s = b.slice();
    s[2] = 16;
    expect(() => decode(s)).toThrow(WireError);
    expect(() => decode(new Uint8Array([PROTOCOL_VERSION, 200]))).toThrow(WireError);
  });
  it('fits 12 ticks of 16 seats in one datagram', () => {
    const m: Msg = {
      t: MSG_CANON,
      epoch: 0,
      base: 0,
      clock: { anchorClock: 0, anchorTick: 0, rate: 1 },
      seatCount: 16,
      ticks: Array.from({ length: 12 }, (_, i) => tick(i, 16)),
    };
    expect(encode(m).length).toBe(canonSize(16, 12));
    expect(canonSize(16, 12)).toBeLessThan(1150);
  });
});

describe('FNV-1a 64', () => {
  it('matches the reference vectors', () => {
    expect(fnv1a64(new Uint8Array())).toBe(0xcbf29ce484222325n);
    expect(fnv1a64(new TextEncoder().encode('a'))).toBe(0xaf63dc4c8601ec8cn);
    expect(fnv1a64(new TextEncoder().encode('foobar'))).toBe(0x85944171f73967e8n);
  });
});

describe('host timeline', () => {
  const mk = (kinds: SeatKind[] = H(3), maxLateTicks = 3) => {
    const log = new CanonLog(kinds.length, kinds);
    return { log, host: new HostTimeline(log, 0, { inputDelay: 2, maxLateTicks }) };
  };

  it('finalises a tick as soon as every connected human has sent it', () => {
    const { host } = mk();
    host.submit(0, 0, 10);
    host.submit(1, 0, 11);
    expect(host.advance(0)).toEqual([]);
    host.submit(2, 0, 12);
    const out = host.advance(0);
    expect(out).toHaveLength(1);
    expect(out[0]).toMatchObject({ tick: 0, inputs: [10, 11, 12], substituted: 0 });
  });

  it('repeats the last input at the deadline and records the substitution', () => {
    const { host } = mk();
    for (let s = 0; s < 3; s++) host.submit(s, 0, 50 + s);
    host.advance(0);
    host.submit(0, 1, 60);
    host.submit(1, 1, 61); // seat 2 is late
    expect(host.advance(3)).toEqual([]); // waits until tick 1 + maxLate
    const [t1] = host.advance(4);
    expect(t1).toMatchObject({ tick: 1, inputs: [60, 61, 52], substituted: 0b100 });
    expect(host.submit(2, 1, 70)).toBe('stale');
    // the late input is still the newest pad of seat 2: it is what "repeat last" uses next
    host.submit(0, 2, 80);
    host.submit(1, 2, 81);
    const [t2] = host.advance(5);
    expect(t2).toMatchObject({ tick: 2, inputs: [80, 81, 70], substituted: 0b100 });
  });

  it('does not wait for disconnected seats, and never finalises far beyond the host clock', () => {
    const { host } = mk();
    host.setConnected(2, false);
    for (let t = 0; t < 10; t++) {
      host.submit(0, t, 1);
      host.submit(1, t, 2);
    }
    const out = host.advance(1);
    expect(out.map((r) => r.tick)).toEqual([0, 1, 2, 3]); // up to hostTick + inputDelay
  });

  it('discards invalid inputs and keeps the first copy of a tick', () => {
    const { host } = mk();
    expect(host.submit(0, 0, packInput(1 << 20, 0, 0))).toBe('invalid');
    expect(host.submit(0, 0, 5)).toBe('ok');
    expect(host.submit(0, 0, 6)).toBe('dup');
    expect(host.submit(0, 9999, 6)).toBe('too-early');
    expect(host.stats.invalid[0]).toBe(1);
  });

  it('stamps queued events on the next tick; drones and returns change who is waited for', () => {
    const { host, log } = mk();
    host.queueEvent({ type: EV_AI_TAKEOVER, seat: 2 });
    host.queueEvent({ type: EV_AI_TAKEOVER, seat: 2 }); // dedup
    host.submit(0, 0, 1);
    host.submit(1, 0, 2);
    const [t0] = host.advance(0); // seat 2 is a drone now: not waited for
    expect(t0.events).toEqual([{ type: EV_AI_TAKEOVER, seat: 2 }]);
    expect(t0.inputs[2]).toBe(0);
    expect(log.kindsAfter(0)).toEqual(['human', 'human', 'ai']);
    host.queueEvent({ type: EV_HUMAN_RETURN, seat: 2 });
    host.submit(0, 1, 1);
    host.submit(1, 1, 2);
    expect(host.advance(1)).toEqual([]); // seat 2 is human again from tick 1: wait for it
    host.submit(2, 1, 7);
    expect(host.advance(1)[0].inputs).toEqual([1, 2, 7]);
    expect(host.cancelEvent(EV_AI_TAKEOVER, 2)).toBe(false);
  });

  it('never waits for AI-filled or empty seats', () => {
    const { host } = mk(['human', 'ai', 'empty']);
    host.submit(0, 0, 4);
    expect(host.advance(0)[0].inputs).toEqual([4, 0, 0]);
  });
});

describe('canonical log and prediction', () => {
  it('buffers out-of-order ticks and fills the gap', () => {
    const log = new CanonLog(2, H(2));
    const r = (t: number, a = t): CanonTick => ({ tick: t, inputs: [a, a], substituted: 0, events: [] });
    expect(log.add(r(1), 0).result).toBe('ahead');
    expect(log.add(r(2), 0).result).toBe('ahead');
    const res = log.add(r(0), 0);
    expect(res.result).toBe('new');
    expect(res.filled.map((x) => x.tick)).toEqual([0, 1, 2]);
    expect(log.next).toBe(3);
    expect(log.add(r(1), 0).result).toBe('dup');
    expect(log.add(r(1, 9), 0).result).toBe('stale'); // same epoch cannot rewrite history
    expect(log.add(r(1, 9), 1).result).toBe('conflict'); // a newer host epoch can
    expect(log.get(1)!.inputs).toEqual([9, 9]);
  });

  it('predicts repeat-last and flags the first mispredicted tick', () => {
    const log = new CanonLog(3, H(3));
    const pred = new Predictor(log, 0);
    log.add({ tick: 0, inputs: [1, 2, 3], substituted: 0, events: [] }, 0);
    const local = (t: number) => 100 + t;
    expect(pred.inputsFor(0, local)).toMatchObject({ canonical: true, inputs: [1, 2, 3] });
    expect(pred.inputsFor(1, local)).toMatchObject({ canonical: false, inputs: [101, 2, 3] });
    expect(pred.inputsFor(2, local)).toMatchObject({ canonical: false, inputs: [102, 2, 3] });
    expect(pred.confirm({ tick: 1, inputs: [101, 2, 3], substituted: 0, events: [] })).toBe(false);
    expect(pred.confirm({ tick: 2, inputs: [102, 5, 3], substituted: 0, events: [] })).toBe(true);
    pred.inputsFor(3, local);
    expect(
      pred.confirm({
        tick: 3,
        inputs: [103, 2, 3],
        substituted: 0,
        events: [{ type: EV_AI_TAKEOVER, seat: 2 }],
      }),
    ).toBe(true);
    expect(pred.predictedCount).toBe(0);
  });
});

describe('desync vote', () => {
  it('finds the minority', () => {
    const t = tallyVotes([
      { seat: 0, hash: 1n },
      { seat: 1, hash: 1n },
      { seat: 2, hash: 2n },
      { seat: 3, hash: 1n },
    ]);
    expect(t).toEqual({ majority: 1n, agree: [0, 1, 3], minority: [2], tieBroken: false });
  });
  it('breaks ties toward the earliest seat in the migration order', () => {
    const t = tallyVotes(
      [
        { seat: 4, hash: 7n },
        { seat: 2, hash: 9n },
      ],
      [2, 4],
    );
    expect(t.majority).toBe(9n);
    expect(t.minority).toEqual([4]);
    expect(t.tieBroken).toBe(true);
  });
  it('is unanimous when all agree', () => {
    expect(
      tallyVotes([
        { seat: 0, hash: 5n },
        { seat: 1, hash: 5n },
      ]).minority,
    ).toEqual([]);
  });
});

describe('host migration order', () => {
  it('starts at the host and lists human seats in cyclic seat order', () => {
    expect(buildMigrationOrder(['ai', 'human', 'human', 'empty', 'human'], 2)).toEqual([2, 4, 1]);
    expect(nextSeatAfter([1, 2, 5, 7], 5)).toBe(7);
    expect(nextSeatAfter([1, 2, 5, 7], 7)).toBe(1);
    expect(nextSeatAfter([3], 3)).toBe(null);
  });
  it('picks the next human seat after the current host, skipping failed and non-human seats', () => {
    const order = [0, 1, 2, 3];
    const kinds: SeatKind[] = ['human', 'ai', 'human', 'human'];
    expect(nextHostCandidate(order, 0, kinds, new Set([0]))).toBe(2);
    expect(nextHostCandidate(order, 2, kinds, new Set([0, 2]))).toBe(3);
    expect(nextHostCandidate(order, 3, kinds, new Set([0, 2, 3]))).toBe(null);
    expect(outranks(order, 1, 3)).toBe(true);
  });
});

describe('clock sync', () => {
  it('uses the lowest-RTT sample', () => {
    const c = new ClockSync();
    c.addSample(0, 1000, 100); // rtt 100 -> offset 1000 + 50 - 100 = 950
    c.addSample(200, 1250, 220); // rtt 20 -> offset 1250 + 10 - 220 = 1040
    expect(c.offset).toBe(1040);
    expect(c.rtt).toBe(20);
    c.rebase();
    expect(c.offset).toBe(1040);
    c.freeze(5);
    expect(c.offset).toBe(5);
  });
});

describe('clock sync: never stepped once locked', () => {
  it('slews towards a new best sample, a fraction of a tick per step', () => {
    const c = new ClockSync();
    for (let i = 0; i < 3; i++) c.addSample(i * 250, 1000 + i * 250 + 20, i * 250 + 40); // rtt 40, offset 1000
    expect(c.offset).toBe(1000);
    c.addSample(1000, 1000 + 1000 + 30 + 10, 1020); // rtt 20, offset 1030: the new best
    expect(c.estimate).toBe(1030);
    let prev = c.offsetAt(1020);
    for (let t = 1036; t <= 31_020; t += 16) {
      const o = c.offsetAt(t);
      expect(Math.abs(o - prev)).toBeLessThan(0.5); // under 0.5 ms a 16 ms frame
      prev = o;
    }
    expect(c.offset).toBeCloseTo(1030, 0);
    expect(c.steps).toBe(0);
  });
  it('leaves out a sample that waited in a queue', () => {
    const c = new ClockSync();
    for (let i = 0; i < 3; i++) c.addSample(i * 250, 500 + i * 250 + 20, i * 250 + 40);
    c.addSample(1000, 5000, 1400); // rtt 400 > 40 x 1.8 + 25
    expect(c.rejected).toBe(1);
    expect(c.estimate).toBe(500);
  });
  it('takes a jump over 250 ms at once (a clock set)', () => {
    const c = new ClockSync();
    for (let i = 0; i < 3; i++) c.addSample(i * 250, i * 250 + 20, i * 250 + 40);
    for (let i = 3; i < 20; i++) c.addSample(i * 250, i * 250 + 1656 + 20, i * 250 + 40);
    c.offsetAt(20 * 250);
    expect(c.offset).toBeCloseTo(1656, 0);
    expect(c.steps).toBe(1);
  });
});

describe('a peer whose clock is off the host\'s', () => {
  // the browser's start: each machine's match start from the lobby's startAt and its own server offset (NetMatch)
  const base: MatchInfo = { matchId: 'm', seatCount: 2, seatKinds: ['human', 'human'], hostSeat: 0, migrationOrder: [0, 1], aiTakeover: true, startMs: 10_000 };
  for (const skew of [1656, -1656, 40]) {
    it(`has the host's tick from its first step to the end (its clock ${skew} ms off)`, () => {
      const host = new NetSession({ match: base, seat: 0, now: 10_000, clockOffsetMs: 0 });
      const peer = new NetSession({ match: base, seat: 1, now: 10_000 + skew, clockOffsetMs: -skew });
      const q: { at: number; to: NetSession; bytes: Uint8Array }[] = [];
      let worst = 0;
      for (let t = 10_000; t < 18_000; t += 4) {
        for (const m of q.filter((m) => m.at <= t)) {
          q.splice(q.indexOf(m), 1);
          m.to.receive(m.to === peer ? 0 : 1, m.bytes, m.to === peer ? t + skew : t);
        }
        host.setLocalInput(0, t);
        for (const o of host.update(t)) q.push({ at: t + 22, to: peer, bytes: o.bytes });
        peer.setLocalInput(0, t + skew);
        for (const o of peer.update(t + skew)) q.push({ at: t + 22, to: host, bytes: o.bytes });
        worst = Math.max(worst, Math.abs(peer.timelineTick(t + skew) - host.timelineTick(t)));
      }
      expect(worst).toBeLessThan(0.5);
    });
  }
});

describe('adaptive window (a 400 ms round trip)', () => {
  const base: MatchInfo = { matchId: 'm', seatCount: 2, seatKinds: ['human', 'human'], hostSeat: 0, migrationOrder: [0, 1], aiTakeover: true, startMs: 10_000 };
  function run(adaptiveWindow: boolean) {
    const config = { adaptiveWindow, rollbackWindow: 8, inputDelay: 2, maxInputDelay: 3, adaptiveInputDelay: true };
    const host = new NetSession({ match: base, seat: 0, now: 10_000, config });
    const peer = new NetSession({ match: base, seat: 1, now: 10_000, config });
    const q: { at: number; to: NetSession; bytes: Uint8Array }[] = [];
    let held = 0, steps = 0, sim = -1;
    for (let t = 10_000; t < 25_000; t += 16) {
      for (const m of q.filter((m) => m.at <= t)) {
        q.splice(q.indexOf(m), 1);
        m.to.receive(m.to === peer ? 0 : 1, m.bytes, t);
      }
      host.setLocalInput(1 + (Math.floor(t / 300) % 7), t);
      for (const o of host.update(t)) q.push({ at: t + 200, to: peer, bytes: o.bytes });
      peer.setLocalInput(1 + (Math.floor(t / 500) % 5), t);
      for (const o of peer.update(t)) q.push({ at: t + 200, to: host, bytes: o.bytes });
      if (peer.takeRollback() !== null) sim = Math.min(sim, peer.log.last);
      const target = peer.targetTick(t);
      if (t > 13_000) {
        steps++;
        if (target < Math.floor(peer.tickNow(t))) held++;
      }
      sim = Math.max(sim, target);
    }
    const subs = host.hostStats!.substituted[1];
    return { heldShare: held / steps, window: peer.rollbackWindow, inputDelay: peer.cfg.inputDelay, substituted: subs };
  }
  it('predicts deep enough that the local car is never held, with the input delay at most 3 ticks and the inputs used, not repeated', () => {
    const fixed = run(false), adaptive = run(true);
    expect(fixed.heldShare).toBeGreaterThan(0.5);
    expect(adaptive.heldShare).toBeLessThan(0.02);
    expect(adaptive.window).toBeGreaterThan(8);
    expect(adaptive.inputDelay).toBeLessThanOrEqual(3);
    expect(adaptive.substituted).toBeLessThan(fixed.substituted / 5);
  });
});

describe('time sync (NetSession.simLagTicks)', () => {
  const match: MatchInfo = {
    matchId: 'm', seatCount: 2, seatKinds: ['human', 'human'], hostSeat: 0, migrationOrder: [0, 1], aiTakeover: true, startMs: 0,
  };
  it('moves the simulation and view behind the clock, not the inputs', () => {
    const b = new NetSession({ match, seat: 1, now: 0, config: { inputDelay: 2, rollbackWindow: 1000 } });
    const now = 100 * TICK_MS;
    expect(b.tickNow(now)).toBeCloseTo(100);
    b.simLagTicks = 6;
    expect(b.tickNow(now)).toBeCloseTo(94);
    expect(b.targetTick(now)).toBe(94);
    expect(b.currentTick(now)).toBe(100);   // the inputs are scheduled on the clock: they reach the host on time
  });
});

describe('session (two peers, perfect link)', () => {
  const match: MatchInfo = {
    matchId: 'm',
    seatCount: 3,
    seatKinds: ['human', 'human', 'ai'],
    hostSeat: 0,
    migrationOrder: [0, 1],
    aiTakeover: true,
    startMs: 100,
  };
  const pair = (config = {}) => {
    const a = new NetSession({ match, seat: 0, now: 0, config });
    const b = new NetSession({ match, seat: 1, now: 0, config });
    const net = { up: true };
    const pump = (now: number) => {
      for (const s of [a, b]) {
        s.setLocalInput(packInput(s.seat + 1, 0, 0), now);
        s.takeRollback();
        for (let t = s.predictor.simTick + 1; t <= s.targetTick(now); t++) s.inputsFor(t);
        for (const o of s.update(now)) if (net.up) (o.to === 0 ? a : b).receive(s.seat, o.bytes, now + 1);
      }
    };
    return { a, b, net, pump };
  };

  it('the host slows the timeline clock while the peer lags, without a jump, and the peer follows it', () => {
    const { a, b, pump } = pair({ minRate: 0.94, rateStep: 0.01, rateUpdateMs: 100 });
    let now = 0;
    for (; now < 1000; now += 5) pump(now);
    expect(a.timeline.rate).toBe(1);
    b.simLagTicks = 4;   // the peer's simulation runs 4 ticks behind the clock: 1 - 0.01 * (4 - 1)
    let before = a.timelineTick(now);
    let largestStep = 0;
    for (; now < 3000; now += 5) {
      pump(now);
      const t = a.timelineTick(now);
      largestStep = Math.max(largestStep, t - before);
      before = t;
    }
    expect(a.timeline.rate).toBeCloseTo(0.97, 6);
    expect(a.stats.minRateSet).toBeCloseTo(0.97, 6);
    expect(largestStep).toBeLessThan((5 / TICK_MS) * 1.001);   // never faster than real time: no jump at a re-anchoring
    expect(b.timeline).toEqual(a.timeline);   // the CANONs carry it
    expect(Math.abs(b.timelineTick(now) - a.timelineTick(now))).toBeLessThan(0.25);   // the clock offset estimate's error (ms)
    b.simLagTicks = 0;
    for (; now < 5000; now += 5) pump(now);
    expect(a.timeline.rate).toBe(1);
    expect(b.timeline.rate).toBe(1);
  });

  it('keeps the clock at full rate when minRate is 1 (the default)', () => {
    const { a, b, pump } = pair();
    b.simLagTicks = 10;
    for (let now = 0; now < 2000; now += 5) pump(now);
    expect(a.timeline.rate).toBe(1);
    expect(a.stats.rateChanges).toBe(0);
  });

  it('reports a peer of another protocol version once', () => {
    const { a } = pair();
    const bytes = encode({ t: MSG_PING, seq: 1, t0: 0 });
    bytes[0] = PROTOCOL_VERSION - 1;
    a.receive(1, bytes, 10);
    a.receive(1, bytes, 20);
    expect(a.stats.otherVersion).toBe(2);
    expect(a.stats.badPackets).toBe(0);
    expect(a.drainNotices().filter((n) => n.type === 'version')).toEqual([{ type: 'version', seat: 1, version: PROTOCOL_VERSION - 1 }]);
  });

  it('host and peer agree, and the peer gets its car back after an AI takeover', () => {
    // A long host timeout keeps the peer from claiming the host role during the outage.
    const { a, b, net, pump } = pair({ hostTimeoutMs: 10_000 });
    let now = 0;
    for (; now < 1000; now += 5) pump(now);
    expect(a.log.last).toBeGreaterThan(40);
    expect(b.log.digest(b.log.last)).toBe(a.log.digest(b.log.last));
    expect(a.log.get(10)!.inputs).toEqual([packInput(1, 0, 0), packInput(2, 0, 0), 0]);

    net.up = false; // seat 1 vanishes for longer than dropTimeoutMs (2 s)
    for (; now < 3500; now += 5) pump(now);
    net.up = true;
    for (; now < 4500; now += 5) pump(now);
    const ev = a.log.allEvents();
    expect(ev.find((e) => e.type === EV_AI_TAKEOVER && e.seat === 1)).toBeTruthy();
    expect(ev.find((e) => e.type === EV_HUMAN_RETURN && e.seat === 1)).toBeTruthy();
    expect(b.log.digest(b.log.last)).toBe(a.log.digest(b.log.last));
    expect(b.hostSeat).toBe(0);
    expect(a.role).toBe('host');
  });

  it('a 2-player split resolves to the higher host epoch when the link returns', () => {
    const { a, b, net, pump } = pair();
    let now = 0;
    for (; now < 1000; now += 5) pump(now);
    net.up = false; // both sides go on alone: b claims the host role (epoch 1), a keeps epoch 0
    for (; now < 4000; now += 5) pump(now);
    expect(b.role).toBe('host');
    expect(b.epoch).toBe(1);
    net.up = true;
    for (; now < 5000; now += 5) pump(now);
    expect(a.role).toBe('peer');
    expect(a.hostSeat).toBe(1);
    expect(a.log.digest(b.log.last)).toBe(b.log.digest(b.log.last));
    const ev = b.log.allEvents();
    expect(ev.find((e) => e.type === EV_HOST_CHANGE && e.seat === 1)).toBeTruthy();
    expect(ev.find((e) => e.type === EV_HUMAN_RETURN && e.seat === 0)).toBeTruthy();
  });

  it('counts and drops garbage packets', () => {
    const a = new NetSession({ match, seat: 0, now: 0 });
    a.receive(1, new Uint8Array([PROTOCOL_VERSION, 2, 3]), 0);
    a.receive(0, encode({ t: MSG_PING, seq: 1, t0: 0 }), 0); // from itself
    expect(a.stats.badPackets).toBe(2);
  });
});

describe('adaptive input delay', () => {
  const match: MatchInfo = {
    matchId: 'm',
    seatCount: 2,
    seatKinds: ['human', 'human'],
    hostSeat: 0,
    migrationOrder: [0, 1],
    aiTakeover: true,
    startMs: 0,
  };
  /** A host and a peer whose inputs take `lateMs` to reach the host (the other way is instant). */
  const run = (lateMs: number, untilMs: number, config = {}) => {
    const host = new NetSession({
      match,
      seat: 0,
      now: 0,
      config: { hostTimeoutMs: 60_000, dropTimeoutMs: 60_000, ...config },
    });
    const peer = new NetSession({
      match,
      seat: 1,
      now: 0,
      config: { hostTimeoutMs: 60_000, adaptiveInputDelay: true, ...config },
    });
    const inFlight: { at: number; bytes: Uint8Array }[] = [];
    for (let now = 0; now < untilMs; now += 4) {
      peer.setLocalInput(packInput(2, 0, 0), now);
      for (const o of peer.update(now)) inFlight.push({ at: now + lateMs, bytes: o.bytes });
      while (inFlight.length && inFlight[0].at <= now) host.receive(1, inFlight.shift()!.bytes, now);
      host.setLocalInput(packInput(1, 0, 0), now);
      for (const o of host.update(now)) peer.receive(0, o.bytes, now);
    }
    return { host, peer };
  };

  it('a peer whose inputs keep missing the host deadline raises its delay until they arrive in time', () => {
    // 2 ticks of delay, inputs 150 ms late (9 ticks): the host's 5-tick wait runs out on every tick until the delay is 4; the round
    // trip (150 ms) asks for 5, so the inputs arrive before their ticks
    const { host, peer } = run(150, 8000);
    expect(peer.cfg.inputDelay).toBe(5);
    expect(peer.stats.inputDelayChanges).toBeGreaterThanOrEqual(1);
    // once settled, the host no longer substitutes the peer's input
    const last = host.log.last;
    let substituted = 0;
    for (let t = last - 60; t <= last; t++) if (host.log.get(t)!.substituted & 2) substituted++;
    expect(substituted).toBe(0);
  });

  it('a peer on time keeps its delay, and the host never adapts', () => {
    const { host, peer } = run(10, 4000);
    expect(peer.cfg.inputDelay).toBe(2);
    expect(peer.stats.inputDelayChanges).toBe(0);
    expect(host.cfg.inputDelay).toBe(2);
  });

  it('stays at maxInputDelay however late the inputs are', () => {
    const { peer } = run(400, 8000, { maxInputDelay: 6 });
    expect(peer.cfg.inputDelay).toBe(6);
  });

  it('a slow peer whose inputs leave late raises its delay beyond the round trip', () => {
    // the peer sends only every 100 ms (a slow machine's frames): its oldest scheduled input is 6 ticks old when it leaves
    const host = new NetSession({
      match,
      seat: 0,
      now: 0,
      config: { hostTimeoutMs: 60_000, dropTimeoutMs: 60_000 },
    });
    const peer = new NetSession({
      match,
      seat: 1,
      now: 0,
      config: { hostTimeoutMs: 60_000, adaptiveInputDelay: true },
    });
    const toHost: { at: number; bytes: Uint8Array }[] = [],
      toPeer: { at: number; bytes: Uint8Array }[] = [];
    for (let now = 0; now < 10000; now += 4) {
      while (toPeer.length && toPeer[0].at <= now) peer.receive(0, toPeer.shift()!.bytes, now);
      if (now % 100 === 0) {
        peer.setLocalInput(packInput(2, 0, 0), now);
        for (const o of peer.update(now)) toHost.push({ at: now + 30, bytes: o.bytes });
      }
      while (toHost.length && toHost[0].at <= now) host.receive(1, toHost.shift()!.bytes, now);
      host.setLocalInput(packInput(1, 0, 0), now);
      for (const o of host.update(now)) toPeer.push({ at: now + 30, bytes: o.bytes });
    }
    expect(peer.cfg.inputDelay).toBeGreaterThan(2);
    let substituted = 0;
    for (let t = host.log.last - 120; t <= host.log.last; t++)
      if (host.log.get(t)!.substituted & 2) substituted++;
    expect(substituted).toBe(0);
  });
});

describe('a host that hears a newer term (hostArbiter lobby)', () => {
  const match: MatchInfo = {
    matchId: 'm', seatCount: 2, seatKinds: ['human', 'human'], hostSeat: 0, migrationOrder: [0, 1], aiTakeover: true, startMs: 0,
  };
  it("stops making ticks at a peer's INPUT of a newer term, asks the lobby, and follows the term it gets", () => {
    const a = new NetSession({ match, seat: 0, now: 0, config: { hostArbiter: 'lobby' } });
    let now = 0;
    for (; now <= 500; now += 10) a.update(now);
    const before = a.log.last;
    expect(before).toBeGreaterThan(20);
    expect(a.drainNotices().some((n) => n.type === 'host-check')).toBe(false);
    // seat 1 is on term 1 (the lobby gave it the timeline; this host never got the signal)
    const input: Msg = { t: MSG_INPUT, seat: 1, epoch: 1, lag: 0, next: 0, first: 0, inputs: [] };
    a.receive(1, encode(input), now);
    expect(a.drainNotices()).toContainEqual({ type: 'host-check', seat: 0, epoch: 0 });
    for (const end = now + 1000; now <= end; now += 10) a.update(now);
    expect(a.log.last).toBe(before); // no new tick while the lobby has not answered
    a.confirmHost(1, 1, now, 0);
    expect(a.role).toBe('peer');
    expect(a.hostSeat).toBe(1);
    expect(a.epoch).toBe(1);
  });

  it('an INPUT of its own term changes nothing', () => {
    const a = new NetSession({ match, seat: 0, now: 0, config: { hostArbiter: 'lobby' } });
    for (let now = 0; now <= 200; now += 10) a.update(now);
    a.receive(1, encode({ t: MSG_INPUT, seat: 1, epoch: 0, lag: 0, next: 0, first: 0, inputs: [] }), 210);
    expect(a.drainNotices().some((n) => n.type === 'host-check')).toBe(false);
    expect(a.role).toBe('host');
  });
});
