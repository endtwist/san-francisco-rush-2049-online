/**
 * The lobby's host term: who owns a running match's input timeline, and the term (the protocol's host epoch) it
 * owns it under. Only the lobby moves the term, so two peers can never both hold the host role at the same term:
 * split brain is impossible by construction, whatever the links between the peers do.
 *
 * A peer that hears nothing from the host for hostTimeoutMs reports it (POST /api/rooms/:id/host-lost, in the
 * browser; the protocol simulation calls the same function). The term moves when a majority of the other human
 * seats (by the reporter's canonical seat kinds, so a seat already taken over by a drone does not count) have
 * reported the same host at the same term within REPORT_TTL_MS. One peer with a bad link cannot depose a host the
 * others still hear. The new host is the first seat after the old one in the match's fixed migration order
 * (lib/protocol/migration.ts) among the reporters: a reporter is known to be alive and to hold the timeline.
 *
 * Silence on a peer link is not proof that the host is gone: the link may be the one that failed. When the lobby still sees
 * the host (its page polled the lobby within hostLiveMs: lib/server/rooms.ts), the reports need every other human seat, and at
 * least two of them (a host every other peer has lost while it still talks to the lobby is the common factor; with one other
 * human the two sides cannot tell whose link failed, and the timeline stays where it is). The reporter's answer then says so
 * (hostLive), and it asks the host for a new link instead.
 *
 * Pure: no clock, no I/O. The lobby keeps the state in the room record (lib/server/rooms.ts).
 */

/** The sender of the lobby's own signal messages (fromSeat -1). */
export const LOBBY_SENDER = 'lobby';

/** The lobby's 'host' signal to every member when the term moves. */
export interface HostTermSignal {
  matchId: string;
  term: number;
  hostSeat: number;
  /** The seat that lost the host role. */
  from: number;
  /**
   * The newest canonical tick + 1 any reporter holds (their log.next): the new host takes the timeline up to there from the
   * peers before it finalises a tick of its own, so no tick the old host made canonical is ever replaced.
   */
  resumeAt: number;
}

/** A report counts for this long; peers repeat theirs every hostTimeoutMs while the host stays silent. */
export const REPORT_TTL_MS = 3000;

export interface HostTermState {
  /** The protocol's host epoch: 0 at the match start, +1 at every host change. */
  term: number;
  hostSeat: number;
  /** Reports against the current host at the current term (seat, lobby time, the reporter's log.next). */
  reports: { seat: number; at: number; next: number }[];
  /** Every host change so far: the term it started, the seat it went to, and where its timeline resumes. */
  history: { term: number; hostSeat: number; from: number; resumeAt: number }[];
}

export interface HostLostReport {
  /** The reporting seat. */
  seat: number;
  /** The term and host the reporter is on. */
  term: number;
  hostSeat: number;
  /** The seats that are human at the reporter's last canonical tick. */
  humans: readonly number[];
  /** The reporter's last canonical tick + 1. */
  next: number;
}

export function initialHostTerm(hostSeat: number): HostTermState {
  return { term: 0, hostSeat, reports: [], history: [] };
}

/** Where the current term's timeline resumes (0 at the match start). */
export function resumePoint(state: HostTermState): number {
  const last = state.history[state.history.length - 1];
  return last && last.term === state.term ? last.resumeAt : 0;
}

/**
 * The reports' quorum: a majority of the human seats other than the host; every one of them (two at least) while the lobby
 * still sees the host. Infinity: no number of reports moves the term.
 */
export function reportQuorum(humans: readonly number[], hostSeat: number, hostLive = false): number {
  const others = humans.filter((s) => s !== hostSeat).length;
  if (hostLive) return others >= 2 ? others : Infinity;
  return Math.floor(others / 2) + 1;
}

/** The next host: the first reporter after `hostSeat` in the migration order (cyclic), or null. */
export function successorAmong(
  order: readonly number[],
  hostSeat: number,
  reporters: ReadonlySet<number>,
): number | null {
  const n = order.length;
  const start = Math.max(0, order.indexOf(hostSeat));
  for (let k = 1; k <= n; k++) {
    const s = order[(start + k) % n];
    if (s !== hostSeat && reporters.has(s)) return s;
  }
  return null;
}

/**
 * Take one report. Returns the state to keep and whether the term moved. A report against another term or another
 * host (already replaced, or not yet heard of by the reporter) changes nothing: the caller answers with the current
 * term, which is what that peer needs.
 */
export function reportHostLost(
  state: HostTermState,
  report: HostLostReport,
  migrationOrder: readonly number[],
  now: number,
  hostLive = false,
): { state: HostTermState; changed: boolean; resumeRaised: boolean } {
  const last = state.history[state.history.length - 1];
  if (
    last &&
    report.term === last.term - 1 &&
    report.hostSeat === last.from &&
    report.term === state.term - 1
  ) {
    // a report against the host just replaced, from a peer that holds more of its timeline than the reporters did: the new
    // host must take that too before it resumes (the caller signals the raised resume point)
    if (report.next > last.resumeAt) {
      const history = [...state.history.slice(0, -1), { ...last, resumeAt: report.next }];
      return { state: { ...state, history }, changed: false, resumeRaised: true };
    }
    return { state, changed: false, resumeRaised: false };
  }
  if (report.term !== state.term || report.hostSeat !== state.hostSeat || report.seat === state.hostSeat)
    return { state, changed: false, resumeRaised: false };
  const reports = state.reports.filter((r) => r.seat !== report.seat && now - r.at < REPORT_TTL_MS);
  reports.push({ seat: report.seat, at: now, next: report.next });
  const humans = new Set(report.humans);
  humans.add(report.seat);
  const reporters = new Set(reports.map((r) => r.seat).filter((s) => humans.has(s)));
  if (reporters.size < reportQuorum([...humans], state.hostSeat, hostLive))
    return { state: { ...state, reports }, changed: false, resumeRaised: false };
  const next = successorAmong(migrationOrder, state.hostSeat, reporters);
  if (next === null) return { state: { ...state, reports }, changed: false, resumeRaised: false };
  const term = state.term + 1;
  const resumeAt = Math.max(...reports.map((r) => r.next));
  return {
    state: {
      term,
      hostSeat: next,
      reports: [],
      history: [...state.history, { term, hostSeat: next, from: state.hostSeat, resumeAt }],
    },
    changed: true,
    resumeRaised: false,
  };
}
