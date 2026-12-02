/**
 * The seats that left a race: a player who chose LEAVE RACE (the race menu, browser/race-menu.ts) or whose connection dropped is taken
 * over by a drone (or parked) through the timeline's events, so that the race can still end. Such a seat did not finish the race itself:
 * the results list it as DNF (time -1, which ONLINE RESULTS draws as "DNF"), after every car that finished. A seat that came back (a
 * human-return event) races on as usual. The events are the canonical log's, so every peer marks the same seats.
 */
import { EV_AI_TAKEOVER, EV_HUMAN_RETURN, EV_PARK } from '../../../online/lib/protocol/types.js';
import { OnlineSeatKind, type OnlineResults } from './online-types.js';

export interface TimelineEventRecord {
  tick: number;
  type: number;
  seat: number;
}

/** The seats out of human hands at `upToTick` (taken over or parked, and not back). */
export function seatsLeft(events: readonly TimelineEventRecord[], upToTick: number): Set<number> {
  const left = new Set<number>();
  for (const e of [...events].sort((a, b) => a.tick - b.tick)) {
    if (e.tick > upToTick) break;
    if (e.type === EV_AI_TAKEOVER || e.type === EV_PARK) left.add(e.seat);
    else if (e.type === EV_HUMAN_RETURN) left.delete(e.seat);
  }
  return left;
}

/** The results with the seats that left marked DNF and placed after the cars that finished (otherwise in their order). */
export function markLeftSeats(results: OnlineResults, events: readonly TimelineEventRecord[], overTick: number): OnlineResults {
  const left = seatsLeft(events, overTick);
  const used = results.places.slice(0, results.count);
  const isLeft = (p: (typeof used)[number]) => p.kind === OnlineSeatKind.HUMAN && left.has(p.seat);
  if (!used.some(isLeft)) return results;
  const out = structuredClone(results);
  const finished = used.filter((p) => !isLeft(p)).map((p) => ({ ...p }));
  const dnf = used.filter(isLeft).map((p) => ({ ...p, time_ms: -1 }));
  out.places.splice(0, results.count, ...finished, ...dnf);
  return out;
}
