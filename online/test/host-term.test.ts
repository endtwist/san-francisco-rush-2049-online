import { describe, expect, it } from 'vitest';
import {
  REPORT_TTL_MS,
  initialHostTerm,
  reportHostLost,
  reportQuorum,
  resumePoint,
  successorAmong,
} from '../lib/protocol/host-term.js';

describe('the lobby host term', () => {
  const order = [0, 1, 2, 3];
  const humans = [0, 1, 2, 3];

  it('needs a majority of the other human seats', () => {
    expect(reportQuorum([0, 1, 2, 3], 0)).toBe(2);
    expect(reportQuorum([0, 1], 0)).toBe(1);
    expect(reportQuorum([0, 1, 2, 3, 4], 0)).toBe(3);
    let st = initialHostTerm(0);
    let r = reportHostLost(st, { seat: 2, term: 0, hostSeat: 0, humans, next: 100 }, order, 1000);
    expect(r.changed).toBe(false);
    st = r.state;
    r = reportHostLost(st, { seat: 3, term: 0, hostSeat: 0, humans, next: 100 }, order, 1100);
    expect(r.changed).toBe(true);
    // the first reporter after the old host in the migration order (seat 1 did not report)
    expect(r.state).toMatchObject({ term: 1, hostSeat: 2, reports: [] });
    expect(r.state.history).toEqual([{ term: 1, hostSeat: 2, from: 0, resumeAt: 100 }]);
  });

  it('ignores reports of another term or host, the host itself, and expired reports', () => {
    const st = initialHostTerm(0);
    expect(reportHostLost(st, { seat: 1, term: 1, hostSeat: 0, humans, next: 100 }, order, 0).changed).toBe(
      false,
    );
    expect(
      reportHostLost(st, { seat: 1, term: 0, hostSeat: 2, humans, next: 100 }, order, 0).state.reports,
    ).toEqual([]);
    expect(
      reportHostLost(st, { seat: 0, term: 0, hostSeat: 0, humans, next: 100 }, order, 0).state.reports,
    ).toEqual([]);
    const a = reportHostLost(st, { seat: 1, term: 0, hostSeat: 0, humans, next: 100 }, order, 0).state;
    const b = reportHostLost(
      a,
      { seat: 2, term: 0, hostSeat: 0, humans, next: 100 },
      order,
      REPORT_TTL_MS + 1,
    );
    expect(b.changed).toBe(false); // seat 1's report expired
  });

  it('counts only the seats still human (a seat a drone took over does not vote)', () => {
    const st = initialHostTerm(1);
    const r = reportHostLost(st, { seat: 3, term: 0, hostSeat: 1, humans: [1, 3], next: 7 }, order, 0);
    expect(r.changed).toBe(true);
    expect(r.state.hostSeat).toBe(3);
  });

  it('resumes after the newest tick a reporter holds, raised by a later report against the old host', () => {
    let st = initialHostTerm(0);
    st = reportHostLost(st, { seat: 1, term: 0, hostSeat: 0, humans, next: 380 }, order, 0).state;
    const r = reportHostLost(st, { seat: 2, term: 0, hostSeat: 0, humans, next: 395 }, order, 10);
    expect(r.changed).toBe(true);
    expect(resumePoint(r.state)).toBe(395);
    // seat 3 reports the old host after the change, holding more: the resume point rises
    const late = reportHostLost(r.state, { seat: 3, term: 0, hostSeat: 0, humans, next: 401 }, order, 20);
    expect([late.changed, late.resumeRaised, resumePoint(late.state)]).toEqual([false, true, 401]);
    // one holding less changes nothing
    const less = reportHostLost(late.state, { seat: 3, term: 0, hostSeat: 0, humans, next: 390 }, order, 30);
    expect([less.resumeRaised, resumePoint(less.state)]).toEqual([false, 401]);
    expect(resumePoint(initialHostTerm(0))).toBe(0);
  });

  it('picks the successor cyclically after the old host', () => {
    expect(successorAmong([2, 3, 0, 1], 2, new Set([0, 1]))).toBe(0);
    expect(successorAmong([2, 3, 0, 1], 2, new Set([1, 3]))).toBe(3);
    expect(successorAmong([2, 3, 0, 1], 2, new Set())).toBe(null);
  });
});
