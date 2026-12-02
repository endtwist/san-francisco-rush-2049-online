import { describe, expect, it } from 'vitest';
import { packInput, unpackInput, EV_AI_TAKEOVER, EV_HOST_CHANGE, EV_HUMAN_RETURN, EV_PARK } from '../../../online/lib/protocol/types.js';
import { PAUSE_BUTTON, withoutPause } from '../src/browser/race-menu.js';
import { markLeftSeats, seatsLeft } from '../src/left-seats.js';
import { OnlineSeatKind, emptyResults, type OnlineResults } from '../src/online-types.js';

describe('withoutPause', () => {
  it('drops START and keeps every other button and the stick', () => {
    const A = 0x8000, Z = 0x2000;
    const p = withoutPause(packInput(A | Z | PAUSE_BUTTON, -60, 33));
    expect(unpackInput(p)).toEqual({ buttons: A | Z, x: -60, y: 33 });
  });
  it('leaves a pad without START as it is', () => {
    const p = packInput(0x8000, 12, -5);
    expect(withoutPause(p)).toBe(p);
    expect(withoutPause(0)).toBe(0);
  });
});

function results(rows: { seat: number; kind: OnlineSeatKind; time: number }[]): OnlineResults {
  const r = emptyResults();
  r.valid = 1;
  r.count = rows.length;
  rows.forEach((row, i) => Object.assign(r.places[i], { seat: row.seat, kind: row.kind, name: `S${row.seat}`, time_ms: row.time }));
  return r;
}

describe('seats that left the race', () => {
  it('counts a takeover or a park, not a seat that came back, nor events after the end', () => {
    const events = [
      { tick: 900, type: EV_AI_TAKEOVER, seat: 1 },
      { tick: 100, type: EV_PARK, seat: 2 },
      { tick: 300, type: EV_HUMAN_RETURN, seat: 2 },
      { tick: 950, type: EV_HOST_CHANGE, seat: 3 },
      { tick: 5000, type: EV_AI_TAKEOVER, seat: 3 },
    ];
    expect([...seatsLeft(events, 4000)]).toEqual([1]);
  });

  it('lists a seat that left as DNF after every car that finished', () => {
    const r = results([
      { seat: 4, kind: OnlineSeatKind.AI, time: 61000 },
      { seat: 1, kind: OnlineSeatKind.HUMAN, time: 62000 },
      { seat: 0, kind: OnlineSeatKind.HUMAN, time: 63000 },
      { seat: 5, kind: OnlineSeatKind.AI, time: 64000 },
    ]);
    const out = markLeftSeats(r, [{ tick: 700, type: EV_AI_TAKEOVER, seat: 1 }], 3000);
    expect(out.places.slice(0, 4).map((p) => [p.seat, p.time_ms])).toEqual([
      [4, 61000],
      [0, 63000],
      [5, 64000],
      [1, -1],
    ]);
    expect(out.places[3].name).toBe('S1');
    expect(out.count).toBe(4);
    expect(r.places[1].time_ms).toBe(62000);   // the input is not changed
  });

  it('returns the results unchanged when no human seat left', () => {
    const r = results([{ seat: 0, kind: OnlineSeatKind.HUMAN, time: 60000 }]);
    expect(markLeftSeats(r, [], 3000)).toBe(r);
  });
});
