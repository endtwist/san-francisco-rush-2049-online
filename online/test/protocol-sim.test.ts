/**
 * Protocol simulation: 16 peers over a simulated network (pair latency 30-200 ms, jitter, 2-5 % loss) with a
 * host drop mid-race, a peer drop with AI takeover (and its reconnect), and a forced desync. Every surviving
 * peer must hold the identical canonical input timeline, and its fake game state must equal an independent
 * replay of that timeline.
 */
import { describe, expect, it } from 'vitest';
import { EV_AI_TAKEOVER, EV_HOST_CHANGE, EV_HUMAN_RETURN, EV_PARK, hex64 } from '../lib/protocol/index.js';
import { replay } from './sim/fake-game.js';
import { MatchSim } from './sim/match-sim.js';

const TICKS = 1500; // 25 s of racing

function agreeOnTimeline(sim: MatchSim) {
  const live = sim.livePeers();
  const common = Math.min(...live.map((p) => p.session.log.last));
  const digests = new Set(live.map((p) => hex64(p.session.log.digest(common))));
  return { live, common, digests };
}

describe('16-peer match over a lossy network', () => {
  it.each([2049, 1, 77, 31337, 424242])(
    'seed %i: one canonical timeline through host drop, AI takeover, reconnect and a forced desync',
    (seed) => {
      const sim = new MatchSim({ seats: 16, seed });
      const HOST_DROP = 400,
        PEER_DROP = 700,
        DESYNC = 900,
        PEER_BACK = 1100;

      sim.at(sim.tickTime(HOST_DROP), () => sim.kill(0)); // the host's tab closes
      sim.at(sim.tickTime(PEER_DROP), () => sim.partition(7, true)); // seat 7 loses its connection
      sim.at(sim.tickTime(DESYNC), () => {
        sim.peers[5].game.corruptAt = DESYNC;
      });
      sim.at(sim.tickTime(PEER_BACK), () => sim.partition(7, false)); // seat 7 comes back
      sim.run(sim.tickTime(TICKS) + 600);

      const { live, common, digests } = agreeOnTimeline(sim);
      expect(live.length).toBe(15);
      expect(common).toBeGreaterThan(TICKS - 60);
      expect(digests.size).toBe(1); // every peer holds the same canonical timeline

      // Each peer's (fake) game state at a late confirmed hash tick equals a replay of the agreed log.
      const checkTick = Math.floor((common - 30) / 30) * 30;
      const want = replay(live[0].session.log, checkTick);
      for (const p of live) expect(hex64(p.game.hashAfter(checkTick)), `seat ${p.seat}`).toBe(hex64(want));

      // Host migration: seat 1 (next in the fixed order) took over, and seat 0's car went to a drone.
      const events = live[0].session.log.allEvents();
      const ev = (type: number, seat: number) => events.find((e) => e.type === type && e.seat === seat);
      expect(ev(EV_HOST_CHANGE, 1)).toBeTruthy();
      expect(ev(EV_AI_TAKEOVER, 0)).toBeTruthy();
      for (const p of live) expect(p.session.hostSeat).toBe(1);
      expect(sim.peers[1].session.role).toBe('host');

      // Peer drop: seat 7 became a drone ~dropTimeout after it vanished, and a human again once back.
      const take7 = ev(EV_AI_TAKEOVER, 7)!;
      const back7 = ev(EV_HUMAN_RETURN, 7)!;
      expect(take7.tick).toBeGreaterThan(PEER_DROP);
      expect(take7.tick).toBeLessThan(PEER_DROP + 300);
      expect(back7.tick).toBeGreaterThan(PEER_BACK);
      expect(events.some((e) => e.type === EV_PARK)).toBe(false); // race mode: no parking

      // Forced desync: only seat 5 was ever found in the minority, it re-synced, and hashes agree since.
      const flagged = new Set<number>();
      for (const p of live)
        for (const n of p.notices) if (n.type === 'desync') n.minority.forEach((s) => flagged.add(s));
      expect([...flagged]).toEqual([5]);
      expect(sim.peers[5].game.resyncs).toBeGreaterThanOrEqual(1);
      const lastVerdicts = sim.peers[2].notices.filter((n) => n.type === 'verdict').slice(-5);
      expect(lastVerdicts.length).toBe(5);
      for (const v of lastVerdicts) if (v.type === 'verdict') expect(v.tally.minority).toEqual([]);

      // Every human keeps driving: even the slowest links' inputs reach the timeline (late ones as
      // "repeat last received"), so no seat's pad is frozen.
      for (const p of live) {
        const seen = new Set<number>();
        for (let t = 0; t <= common; t++) seen.add(live[0].session.log.get(t)!.inputs[p.seat]);
        expect(seen.size, `distinct inputs of seat ${p.seat}`).toBeGreaterThan(30);
      }

      // Sanity on the netcode itself.
      const hostStats = sim.peers[1].session.hostStats!;
      expect(hostStats.finalized).toBeGreaterThan(500);
      expect(sim.net.stats.maxPacket).toBeLessThanOrEqual(1200);
      // the network really dropped packets (2-5 % random loss per link, not only the partitioned peers)
      expect(sim.net.stats.lost / sim.net.stats.sent).toBeGreaterThan(0.02);
      const maxDepth = Math.max(...live.map((p) => p.session.stats.maxRollbackDepth));
      expect(maxDepth).toBeGreaterThan(0);
    },
  );

  it('battle mode parks a dropped car instead of handing it to a drone', () => {
    const sim = new MatchSim({ seats: 6, seed: 7, aiTakeover: false });
    sim.at(sim.tickTime(300), () => sim.kill(3));
    sim.run(sim.tickTime(700));
    const { live, digests } = agreeOnTimeline(sim);
    expect(live.length).toBe(5);
    expect(digests.size).toBe(1);
    const events = live[0].session.log.allEvents();
    expect(events.some((e) => e.type === EV_PARK && e.seat === 3)).toBe(true);
    expect(events.some((e) => e.type === EV_AI_TAKEOVER)).toBe(false);
  });

  it('keeps AI-filled and empty seats neutral and never waits for them', () => {
    const kinds = ['human', 'ai', 'human', 'empty', 'ai', 'human'] as const;
    const sim = new MatchSim({ seats: 6, seed: 11, seatKinds: [...kinds] });
    sim.run(sim.tickTime(400));
    const { live, digests, common } = agreeOnTimeline(sim);
    expect(live.length).toBe(3);
    expect(digests.size).toBe(1);
    for (let t = 0; t <= common; t++) {
      const r = live[0].session.log.get(t)!;
      expect(r.inputs[1]).toBe(0);
      expect(r.inputs[3]).toBe(0);
      expect(r.inputs[4]).toBe(0);
    }
  });

  it('is deterministic for a given seed', () => {
    const run = () => {
      const sim = new MatchSim({ seats: 8, seed: 99 });
      sim.at(sim.tickTime(200), () => sim.kill(0));
      sim.run(sim.tickTime(500));
      const { digests, common } = agreeOnTimeline(sim);
      return [...digests][0] + '@' + common;
    };
    expect(run()).toBe(run());
  });
});

describe('star with the lobby as the host arbiter (the browser setup)', () => {
  // 4 humans and 12 drones, as the browser end-to-end run; peers link only to the host
  const kinds = Array.from({ length: 16 }, (_, s) => (s < 4 ? 'human' : 'ai'));
  const star = (seed: number) => new MatchSim({ seats: 16, seed, seatKinds: kinds, lobby: {} });
  const desyncs = (sim: MatchSim) =>
    sim.livePeers().flatMap((p) => p.notices.filter((n) => n.type === 'desync'));

  function checkReplay(sim: MatchSim, common: number) {
    const checkTick = Math.floor((common - 30) / 30) * 30;
    const want = replay(sim.livePeers()[0].session.log, checkTick);
    for (const p of sim.livePeers())
      expect(hex64(p.game.hashAfter(checkTick)), `seat ${p.seat}`).toBe(hex64(want));
  }

  it.each([2049, 5, 808])(
    'seed %i: the host tab closes; the lobby moves the term, one timeline, its car to a drone',
    (seed) => {
      const sim = star(seed);
      sim.at(sim.tickTime(400), () => sim.kill(0));
      sim.run(sim.tickTime(1500) + 600);
      const { live, common, digests } = agreeOnTimeline(sim);
      expect(live.length).toBe(3);
      expect(common).toBeGreaterThan(1500 - 60);
      expect(digests.size).toBe(1);
      expect(sim.lobby!.term.term).toBe(1);
      const newHost = sim.lobby!.term.hostSeat;
      expect(newHost).not.toBe(0);
      for (const p of live) {
        expect(p.session.hostSeat).toBe(newHost);
        expect(p.session.epoch).toBe(1);
        expect(p.session.role).toBe(p.seat === newHost ? 'host' : 'peer');
      }
      const events = live[0].session.log.allEvents();
      expect(events.find((e) => e.type === EV_HOST_CHANGE && e.seat === newHost)).toBeTruthy();
      // the new host resumes at the newest tick the old one got out (a few ticks before the tab closed): the takeover is
      // stamped on the new term's first tick, with the host change
      const take0 = events.find((e) => e.type === EV_AI_TAKEOVER && e.seat === 0)!;
      const change = events.find((e) => e.type === EV_HOST_CHANGE)!;
      expect(take0.tick).toBe(change.tick);
      expect(take0.tick).toBeGreaterThan(380);
      expect(events.some((e) => e.type === EV_HUMAN_RETURN && e.seat === 0)).toBe(false);
      expect(desyncs(sim)).toEqual([]);
      checkReplay(sim, common);
    },
  );

  it.each([2049, 5])('seed %i: the host freezes for 3 s and comes back as a peer of the new host', (seed) => {
    const sim = star(seed);
    sim.at(sim.tickTime(400), () => sim.freeze(0, 3000));
    sim.run(sim.tickTime(1500) + 600);
    const { live, common, digests } = agreeOnTimeline(sim);
    expect(live.length).toBe(4);
    expect(common).toBeGreaterThan(1500 - 60);
    expect(digests.size).toBe(1); // the old host's ticks after the freeze never reached the timeline
    expect(sim.lobby!.term.term).toBe(1);
    const newHost = sim.lobby!.term.hostSeat;
    for (const p of live) expect([p.session.hostSeat, p.session.epoch]).toEqual([newHost, 1]);
    expect(sim.peers[0].session.role).toBe('peer');
    const events = live[0].session.log.allEvents();
    const take0 = events.find((e) => e.type === EV_AI_TAKEOVER && e.seat === 0)!;
    const back0 = events.find((e) => e.type === EV_HUMAN_RETURN && e.seat === 0)!;
    expect(take0).toBeTruthy();
    expect(back0.tick).toBeGreaterThan(take0.tick);
    expect(desyncs(sim)).toEqual([]);
    checkReplay(sim, common);
    // the old host drives again after its return
    const seen = new Set<number>();
    for (let t = back0.tick + 1; t <= common; t++) seen.add(live[0].session.log.get(t)!.inputs[0]);
    expect(seen.size).toBeGreaterThan(10);
  });

  it.each([2049, 5, 808])(
    'seed %i: the survivor holding the most ticks links to the new host after the gather budget; no canonical tick changes',
    (seed) => {
      // seats 2 and 3 re-link 3 s late (the gather budget is 1.5 s); seat 1 misses the host's last ticks before it dies
      const sim = new MatchSim({
        seats: 16,
        seed,
        seatKinds: kinds,
        lobby: { lateRelink: { 2: 3000, 3: 3000 } },
        config: { gatherTimeoutMs: 1500 },
      });
      const atKill = new Map<number, number>();
      sim.at(sim.tickTime(400) - 300, () => sim.partition(1, true));
      sim.at(sim.tickTime(400), () => {
        sim.partition(1, false);
        sim.kill(0);
        for (const p of sim.livePeers()) atKill.set(p.seat, p.session.log.next);
      });
      sim.run(sim.tickTime(1500) + 600);
      const { live, common, digests } = agreeOnTimeline(sim);
      expect(live.length).toBe(3);
      expect(digests.size).toBe(1);
      const newHost = sim.lobby!.term.hostSeat;
      // the case this covers: a survivor held more of the old host's timeline than the new host did
      expect(Math.max(...atKill.values())).toBeGreaterThan(atKill.get(newHost)!);
      for (const p of live) {
        // every tick a peer held as canonical when the host died is in the final timeline unchanged
        const held = atKill.get(p.seat)! - 1;
        expect(hex64(p.session.log.digest(held)), `seat ${p.seat}`).toBe(
          hex64(live[0].session.log.digest(held)),
        );
        expect(p.session.stats.truncatedTicks, `seat ${p.seat}`).toBe(0);
      }
      expect(sim.lobby!.term.history[0].resumeAt).toBeGreaterThanOrEqual(Math.max(...atKill.values()));
      expect(desyncs(sim)).toEqual([]);
      checkReplay(sim, common);
    },
  );

  it('a peer that lost a stretch of ticks gets them again from a host whose every frame has fresh ticks', () => {
    // a busy tab: frames of 50 ms, so every host update finalises new ticks; seat 2 misses 1 s of them (no takeover)
    const sim = new MatchSim({ seats: 16, seed: 31, seatKinds: kinds, lobby: {}, frameMs: 50 });
    sim.at(sim.tickTime(300), () => sim.partition(2, true));
    sim.at(sim.tickTime(300) + 1000, () => sim.partition(2, false));
    sim.run(sim.tickTime(900));
    const { live, digests, common } = agreeOnTimeline(sim);
    expect(live.length).toBe(4);
    expect(digests.size).toBe(1);
    expect(common).toBeGreaterThan(900 - 60);
  });

  it('a host that freezes for less than the host timeout keeps the term', () => {
    const sim = star(17);
    sim.at(sim.tickTime(400), () => sim.freeze(0, 400));
    sim.run(sim.tickTime(900));
    const { live, digests, common } = agreeOnTimeline(sim);
    expect(live.length).toBe(4);
    expect(digests.size).toBe(1);
    expect(common).toBeGreaterThan(900 - 60);
    expect(sim.lobby!.term.term).toBe(0);
    expect(sim.lobby!.reports).toBe(0);
    expect(sim.peers[0].session.role).toBe('host');
  });

  it('one peer that loses its link cannot depose a host the others still hear', () => {
    const sim = star(23);
    sim.at(sim.tickTime(300), () => sim.partition(2, true));
    sim.at(sim.tickTime(300) + 4000, () => sim.partition(2, false));
    sim.run(sim.tickTime(1000));
    const { live, digests, common } = agreeOnTimeline(sim);
    expect(live.length).toBe(4);
    expect(digests.size).toBe(1);
    expect(common).toBeGreaterThan(1000 - 60); // seat 2 caught up on everything it missed
    expect(sim.lobby!.reports).toBeGreaterThan(0); // seat 2 did report
    expect(sim.lobby!.term.term).toBe(0);
    for (const p of live) expect(p.session.hostSeat).toBe(0);
    const events = live[0].session.log.allEvents();
    expect(events.some((e) => e.type === EV_AI_TAKEOVER && e.seat === 2)).toBe(true);
    expect(events.some((e) => e.type === EV_HUMAN_RETURN && e.seat === 2)).toBe(true);
    expect(desyncs(sim)).toEqual([]);
  });
});

describe('a host change at the race start (the browser run where the old host froze at tick 33)', () => {
  // 2 humans and 14 drones, the browser's timeouts: seat 1 hears nothing from the host for the race's first 1.6 s, reports it,
  // and the lobby gives it the term while it holds no canonical tick; the old host meanwhile finalised a few hundred ticks of its
  // own. On the relink the old host drops them all (they are not the new host's), while its INPUTs from before the drop, still
  // in flight, ack ticks it no longer holds.
  const kinds = Array.from({ length: 16 }, (_, s) => (s < 2 ? 'human' : 'ai'));
  it.each(Array.from({ length: 24 }, (_, i) => i * 97 + 5))('seed %i: the old host catches up on the new host\'s timeline and races on', (seed) => {
    const sim = new MatchSim({
      seats: 16,
      seed,
      seatKinds: kinds,
      lobby: {},
      config: { hostTimeoutMs: 1200, gatherTimeoutMs: 1500, relinkGraceMs: 10000 },
      net: { jitter: 0.6 },
    });
    sim.at(sim.tickTime(0), () => sim.partition(1, true));
    sim.at(sim.tickTime(0) + 1600, () => sim.partition(1, false));
    sim.run(sim.tickTime(1500) + 600);
    const { live, common, digests } = agreeOnTimeline(sim);
    expect(live.length).toBe(2);
    expect(sim.lobby!.term.hostSeat).toBe(1);
    expect(digests.size).toBe(1);
    // no page stays behind: both hold the timeline up to the end of the run
    expect(common).toBeGreaterThan(1500 - 60);
    expect(sim.peers[0].session.stats.truncatedTicks).toBeGreaterThan(0);
  });

  it.each([2049, 5, 808])('seed %i: a host whose first race frame takes 2.5 s keeps the term inside the start grace', (seed) => {
    const sim = new MatchSim({
      seats: 16,
      seed,
      seatKinds: kinds,
      lobby: {},
      config: { hostTimeoutMs: 1200, gatherTimeoutMs: 1500, relinkGraceMs: 10000, startGraceMs: 6000 },
    });
    sim.at(sim.tickTime(3), () => sim.freeze(0, 2500));
    sim.run(sim.tickTime(900));
    const { live, common, digests } = agreeOnTimeline(sim);
    expect(live.length).toBe(2);
    expect(digests.size).toBe(1);
    expect(common).toBeGreaterThan(900 - 60);
    expect(sim.lobby!.reports).toBe(0);
    expect(sim.lobby!.term.term).toBe(0);
    expect(sim.peers[0].session.role).toBe('host');
  });

  it('after the start grace a silent host is still reported', () => {
    const sim = new MatchSim({
      seats: 16,
      seed: 3,
      seatKinds: kinds,
      lobby: {},
      config: { hostTimeoutMs: 1200, gatherTimeoutMs: 1500, relinkGraceMs: 10000, startGraceMs: 6000 },
    });
    sim.at(sim.tickTime(0) + 1000, () => sim.kill(0));
    sim.run(sim.tickTime(900));
    expect(sim.lobby!.term.hostSeat).toBe(1);
    expect(sim.peers[1].session.role).toBe('host');
    expect(sim.peers[1].session.log.last).toBeGreaterThan(900 - 60);
  });
});

describe('a host the lobby still sees (the browser run where the link failed at the start)', () => {
  // 2 humans and 14 drones, the browser's timeouts. The link between the two pages fails, both pages keep running: the peer's
  // reports meet a host the lobby still sees, so the term stays; the host races on with a drone in the peer's seat, and the peer
  // catches up on the one timeline when the link is back.
  const kinds = Array.from({ length: 16 }, (_, s) => (s < 2 ? 'human' : 'ai'));
  const config = { hostTimeoutMs: 1200, gatherTimeoutMs: 1500, relinkGraceMs: 10000, startGraceMs: 6000 };
  it.each([7, 2049, 31337])('seed %i: a failed link never moves the term', (seed) => {
    const sim = new MatchSim({ seats: 16, seed, seatKinds: kinds, lobby: { seesHosts: true }, config });
    sim.at(sim.tickTime(0), () => sim.partition(1, true));
    sim.at(sim.tickTime(0) + 12000, () => sim.partition(1, false));
    sim.run(sim.tickTime(1500) + 600);
    const { live, common, digests } = agreeOnTimeline(sim);
    expect(live.length).toBe(2);
    expect(sim.lobby!.reports).toBeGreaterThan(0); // seat 1 did report
    expect(sim.lobby!.term.term).toBe(0);
    for (const p of live) expect(p.session.hostSeat).toBe(0);
    expect(sim.peers[0].session.role).toBe('host');
    expect(digests.size).toBe(1);
    expect(common).toBeGreaterThan(1500 - 60);
  });

  it.each([7, 2049, 31337])(
    'seed %i: a deposed host that never got the lobby\'s signal follows the newer term once it hears it',
    (seed) => {
      // the host's links fail and the lobby does not see it either (a starved page), so the term moves; its mailbox's signal is lost.
      // When its links come back, the newer term's datagrams (the new host's CANON, the peer's INPUT) depose it.
      const sim = new MatchSim({ seats: 16, seed, seatKinds: kinds, lobby: { deaf: [0] }, config });
      sim.at(sim.tickTime(300), () => sim.partition(0, true));
      sim.at(sim.tickTime(300) + 6000, () => sim.partition(0, false));
      sim.run(sim.tickTime(1500) + 600);
      const { live, common, digests } = agreeOnTimeline(sim);
      expect(live.length).toBe(2);
      expect(sim.lobby!.term.term).toBe(1);
      expect(sim.lobby!.term.hostSeat).toBe(1);
      expect(sim.peers[0].session.role).toBe('peer');
      expect(sim.peers[0].session.hostSeat).toBe(1);
      expect(digests.size).toBe(1);
      expect(common).toBeGreaterThan(1500 - 60);
    },
  );
});
