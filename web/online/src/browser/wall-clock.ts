/**
 * Wall-clock time (Date.now's epoch, ms) at performance.now's resolution, the same in every realm of the page: the page and its
 * workers. performance.timeOrigin + performance.now() is not: each realm's origin is fixed when the realm is made, and the monotonic
 * clock under performance.now stops while the machine sleeps, so the page's reading falls behind a worker made later by every sleep
 * since the page loaded (the draw clock then put the picture that far behind the worker's frames). Date.now is on the machine's wall
 * clock in every realm, at 1 ms; this follows it, smooth, re-anchored only when the two part by more than REANCHOR_MS.
 */
const REANCHOR_MS = 20;
let base = Date.now() - performance.now();

/** Now, on the wall clock. */
export function wallNow(): number {
  const p = performance.now();
  const d = Date.now();
  if (Math.abs(d - (base + p)) > REANCHOR_MS) base = d - p;
  return base + p;
}

/** A performance.now() time of this realm (an animation frame's), on the wall clock. */
export function wallAt(perfMs: number): number {
  wallNow();
  return base + perfMs;
}
