import { describe, expect, it } from 'vitest';
import {
  CanonLog,
  MSG_SNAPSHOT,
  MSG_WATCH,
  PlaybackClock,
  SPECTATOR_LINK_BASE,
  SpectatorFeed,
  SpectatorStream,
  decode,
  encode,
  isSpectatorLink,
  type CanonTick,
  type SeatKind,
  type TimelineClock,
} from '../lib/protocol/index.js';
import { TICK_MS } from '../lib/protocol/types.js';

const KINDS: SeatKind[] = ['human', 'human', 'ai'];
const CLOCK: TimelineClock = { anchorClock: 1000, anchorTick: 0, rate: 1 };

function tick(t: number, salt = 0): CanonTick {
  return {
    tick: t,
    inputs: [t * 3 + salt, t * 5 + salt, 0],
    substituted: 0,
    events: t === 7 ? [{ type: 1, seat: 1 }] : [],
  };
}

function logOf(n: number, salt = 0): CanonLog {
  const log = new CanonLog(KINDS.length, KINDS);
  for (let t = 0; t < n; t++) log.add(tick(t, salt), 0);
  return log;
}

function image(t: number, size: number) {
  const bytes = new Uint8Array(size);
  for (let i = 0; i < size; i++) bytes[i] = (i * 31 + t) & 0xff;
  return { tick: t, bytes };
}

/** Everything the feed sends to `link` goes into the stream. */
function deliver(
  out: { to: number; bytes: Uint8Array }[],
  link: number,
  stream: SpectatorStream,
  now = 0,
  simulated = -1,
) {
  for (const o of out) if (o.to === link) stream.receive(o.bytes, now, simulated);
}

describe('spectator wire messages', () => {
  it('WATCH and SNAPSHOT round-trip', () => {
    expect(decode(encode({ t: MSG_WATCH, next: 1234 }))).toEqual({ t: MSG_WATCH, next: 1234 });
    const piece = new Uint8Array([1, 2, 3, 250]);
    expect(decode(encode({ t: MSG_SNAPSHOT, tick: 600, total: 10, offset: 6, bytes: piece }))).toEqual({
      t: MSG_SNAPSHOT,
      tick: 600,
      total: 10,
      offset: 6,
      bytes: piece,
    });
  });
  it('a snapshot piece past its total is refused', () => {
    expect(() =>
      encode({ t: MSG_SNAPSHOT, tick: 1, total: 3, offset: 2, bytes: new Uint8Array(2) }),
    ).toThrow();
  });
  it('spectator links are never seats', () => {
    expect(isSpectatorLink(SPECTATOR_LINK_BASE)).toBe(true);
    expect(isSpectatorLink(15)).toBe(false);
  });
});

describe('SpectatorFeed and SpectatorStream', () => {
  it('a new spectator gets the snapshot in pieces, then every canonical tick after it', () => {
    const log = logOf(700);
    const feed = new SpectatorFeed({
      pieceBytes: 1000,
      snapshotBytesPerUpdate: 2500,
      ticksPerMessage: 50,
      ticksPerUpdate: 120,
    });
    const stream = new SpectatorStream();
    const link = SPECTATOR_LINK_BASE + 1;
    feed.receive(link, stream.watchMessage(), 0);
    expect(feed.snapshotWanted).toBe(true);
    expect(feed.update(log, 0, 0, CLOCK)).toEqual([]); // nothing to send before the snapshot is in
    const img = image(599, 6100);
    feed.provideSnapshot(img);
    expect(feed.snapshotWanted).toBe(false);
    for (let k = 0; k < 10 && stream.newest < 699; k++)
      deliver(feed.update(log, 0, 0, CLOCK), link, stream, k);
    expect(stream.snapshot?.tick).toBe(599);
    expect(stream.snapshot?.bytes).toEqual(img.bytes);
    expect(stream.newest).toBe(699);
    expect(stream.has(599)).toBe(false);
    expect(stream.inputsFor(600)).toEqual({
      tick: 600,
      inputs: tick(600).inputs,
      events: [],
      canonical: true,
    });
    expect(stream.stats.snapshotBytes).toBe(6100);
    expect(feed.stats.snapshotsSent).toBe(1);
    // the log grows: only the new ticks go out
    log.add(tick(700), 0);
    log.add(tick(701), 0);
    const more = feed.update(log, 0, 0, CLOCK);
    expect(more.length).toBe(1);
    deliver(more, link, stream);
    expect(stream.newest).toBe(701);
    expect(stream.clock).toEqual(CLOCK);
  });

  it('a snapshot is sent a bounded amount per update', () => {
    const feed = new SpectatorFeed({ pieceBytes: 1000, snapshotBytesPerUpdate: 2000 });
    feed.receive(SPECTATOR_LINK_BASE, new SpectatorStream().watchMessage(), 0);
    feed.provideSnapshot(image(10, 5000));
    const first = feed.update(logOf(20), 0, 0, CLOCK);
    expect(first.length).toBe(2);
    expect(first.every((o) => decode(o.bytes).t === MSG_SNAPSHOT)).toBe(true);
  });

  it('several spectators waiting share one snapshot; one that comes later asks for its own', () => {
    const log = logOf(300);
    const feed = new SpectatorFeed();
    const a = new SpectatorStream(),
      b = new SpectatorStream(),
      c = new SpectatorStream();
    feed.receive(SPECTATOR_LINK_BASE, a.watchMessage(), 0);
    feed.receive(SPECTATOR_LINK_BASE + 1, b.watchMessage(), 0);
    feed.provideSnapshot(image(200, 300));
    feed.receive(SPECTATOR_LINK_BASE + 2, c.watchMessage(), 0);
    expect(feed.snapshotWanted).toBe(true);
    const out = feed.update(log, 0, 0, CLOCK);
    deliver(out, SPECTATOR_LINK_BASE, a);
    deliver(out, SPECTATOR_LINK_BASE + 1, b);
    deliver(out, SPECTATOR_LINK_BASE + 2, c);
    expect([a.snapshot?.tick, b.snapshot?.tick, c.snapshot]).toEqual([200, 200, null]);
    expect([a.newest, b.newest]).toEqual([299, 299]);
    feed.provideSnapshot(image(290, 100));
    deliver(feed.update(log, 0, 0, CLOCK), SPECTATOR_LINK_BASE + 2, c);
    expect(c.snapshot?.tick).toBe(290);
    expect(c.newest).toBe(299);
  });

  it('after a host change the spectator asks the new host for the ticks it lacks, no snapshot', () => {
    const old = new SpectatorFeed();
    const stream = new SpectatorStream();
    old.receive(SPECTATOR_LINK_BASE, stream.watchMessage(), 0);
    old.provideSnapshot(image(100, 50));
    deliver(old.update(logOf(150), 0, 0, CLOCK), SPECTATOR_LINK_BASE, stream);
    expect(stream.newest).toBe(149);
    // the new host's log runs further; the spectator's WATCH says where it is
    const watch = decode(stream.watchMessage());
    expect(watch).toEqual({ t: MSG_WATCH, next: 150 });
    const fresh = new SpectatorFeed();
    fresh.receive(SPECTATOR_LINK_BASE + 5, stream.watchMessage(), 10);
    expect(fresh.snapshotWanted).toBe(false);
    const out = fresh.update(logOf(260), 1, 150, CLOCK);
    expect(out.every((o) => decode(o.bytes).t !== MSG_SNAPSHOT)).toBe(true);
    deliver(out, SPECTATOR_LINK_BASE + 5, stream);
    expect(stream.newest).toBe(259);
    expect(stream.epoch).toBe(1);
  });

  it('a tick resent with other inputs is taken while not yet simulated, and asks for a restart once it was', () => {
    const feed = new SpectatorFeed();
    const stream = new SpectatorStream();
    feed.receive(SPECTATOR_LINK_BASE, stream.watchMessage(), 0);
    feed.provideSnapshot(image(10, 20));
    deliver(feed.update(logOf(40), 0, 0, CLOCK), SPECTATOR_LINK_BASE, stream, 0, 10);
    // a new host whose timeline differs from tick 30 on resends from 30 (its own feed, the spectator's next was 40)
    const split = new SpectatorFeed();
    split.receive(SPECTATOR_LINK_BASE, encode({ t: MSG_WATCH, next: 30 }), 0);
    const other = logOf(30);
    for (let t = 30; t < 40; t++) other.add(tick(t, 1), 1);
    deliver(split.update(other, 1, 30, CLOCK), SPECTATOR_LINK_BASE, stream, 0, 20);
    expect(stream.restartNeeded).toBe(false);
    expect(stream.inputsFor(35).inputs).toEqual(tick(35, 1).inputs);
    const again = new SpectatorFeed();
    again.receive(SPECTATOR_LINK_BASE, encode({ t: MSG_WATCH, next: 30 }), 0);
    deliver(again.update(logOf(40, 2), 2, 30, CLOCK), SPECTATOR_LINK_BASE, stream, 0, 36);
    expect(stream.stats.conflicts).toBeGreaterThan(0);
    expect(stream.restartNeeded).toBe(true);
    expect(decode(stream.watchMessage())).toEqual({ t: MSG_WATCH, next: 0 });
    stream.restart();
    expect(stream.snapshot).toBe(null);
  });

  it('a dropped link is forgotten', () => {
    const feed = new SpectatorFeed();
    feed.receive(SPECTATOR_LINK_BASE, encode({ t: MSG_WATCH, next: 5 }), 0);
    expect(feed.links).toEqual([SPECTATOR_LINK_BASE]);
    feed.drop(SPECTATOR_LINK_BASE);
    expect(feed.links).toEqual([]);
    feed.receive(SPECTATOR_LINK_BASE, new Uint8Array([1, 2]), 0);
    expect(feed.stats.badPackets).toBe(1);
  });
});

describe('PlaybackClock', () => {
  it('closes the gap to its delay faster than real time, then runs at the race rate', () => {
    const clock = new PlaybackClock({ delayTicks: 45, maxSpeedup: 2 });
    clock.start(500, 0);
    let newest = 600,
      now = 0;
    for (let k = 0; k < 300; k++) {
      now += TICK_MS;
      newest++;
      clock.update(now, newest);
    }
    expect(newest - clock.tick).toBeGreaterThan(44);
    expect(newest - clock.tick).toBeLessThan(47);
    const before = clock.tick;
    for (let k = 0; k < 60; k++) {
      now += TICK_MS;
      newest++;
      clock.update(now, newest);
    }
    expect(clock.tick - before).toBeCloseTo(60, 0);
  });
  it('never runs past the newest canonical tick', () => {
    const clock = new PlaybackClock({ delayTicks: 10 });
    clock.start(100, 0);
    expect(clock.update(5000, 105)).toBe(105);
    expect(clock.waits).toBe(1);
  });
  it('follows a slower race clock', () => {
    const clock = new PlaybackClock({ delayTicks: 10 });
    clock.start(100, 0);
    clock.update(1000, 200 + 10, 0.95);
    expect(clock.ticksPerMs).toBeCloseTo((0.95 / TICK_MS) * 2, 5);
  });
});
