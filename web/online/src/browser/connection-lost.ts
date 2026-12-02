/**
 * The match page's "connection lost" notice: drawn over the race when no canonical tick has come for a while (the host is gone, the
 * link is down, a host change is under way). It says that the game is reconnecting and how long it has been; after a longer wait it
 * offers to return to the lobby (its button, or Escape). It goes away by itself as soon as canonical ticks come again.
 */

/** No canonical tick for this long: the notice shows (a host change takes about 2-3 s; a normal race never waits 1 s). */
export const NOTICE_AFTER_MS = 2500;
/** No canonical tick for this long: the notice offers the way back to the lobby. */
export const OFFER_LEAVE_AFTER_MS = 15000;

export class ConnectionLostNotice {
  private readonly box: HTMLDivElement;
  private readonly line: HTMLDivElement;
  private readonly leaveButton: HTMLButtonElement;
  private readonly onKey = (e: KeyboardEvent) => {
    if (e.key === 'Escape' && this.leaveOffered) this.leave();
  };
  private shownSinceMs: number | null = null;
  private leaveOffered = false;
  private left = false;
  /** How many times the notice showed, and for how long in all (ms): the match log keeps both. */
  timesShown = 0;
  shownMs = 0;

  constructor(
    parent: HTMLElement,
    private readonly onLeave: () => void,
  ) {
    this.box = document.createElement('div');
    this.box.className = 'rush-connection-lost';
    this.box.setAttribute('role', 'alert');
    Object.assign(this.box.style, {
      position: 'fixed',
      left: '50%',
      top: '50%',
      transform: 'translate(-50%, -50%)',
      padding: '18px 28px',
      background: 'rgba(8, 10, 24, 0.86)',
      border: '2px solid #f2c230',
      color: '#ffffff',
      font: 'bold 18px/1.4 system-ui, sans-serif',
      letterSpacing: '0.08em',
      textAlign: 'center',
      textTransform: 'uppercase',
      zIndex: '20',
      display: 'none',
      maxWidth: 'calc(100vw - 32px)',
      boxSizing: 'border-box',
    } satisfies Partial<CSSStyleDeclaration>);
    const title = document.createElement('div');
    title.textContent = 'Connection lost';
    title.style.color = '#f2c230';
    this.line = document.createElement('div');
    this.line.style.fontSize = '14px';
    this.leaveButton = document.createElement('button');
    this.leaveButton.textContent = 'Return to lobby (Esc)';
    Object.assign(this.leaveButton.style, {
      marginTop: '12px',
      padding: '6px 16px',
      font: 'bold 14px system-ui, sans-serif',
      letterSpacing: '0.08em',
      textTransform: 'uppercase',
      background: '#f2c230',
      color: '#080a18',
      border: 'none',
      cursor: 'pointer',
      display: 'none',
    } satisfies Partial<CSSStyleDeclaration>);
    this.leaveButton.addEventListener('click', () => this.leave());
    this.box.append(title, this.line, this.leaveButton);
    parent.append(this.box);
    window.addEventListener('keydown', this.onKey);
  }

  /** Whether it is on screen now. */
  get shown(): boolean {
    return this.shownSinceMs !== null;
  }

  /** Every display frame: `waitingMs` is how long it has been since the last new canonical tick. */
  update(now: number, waitingMs: number): void {
    if (this.left) return;
    if (waitingMs < NOTICE_AFTER_MS) {
      if (this.shownSinceMs !== null) {
        this.shownMs += now - this.shownSinceMs;
        this.shownSinceMs = null;
        this.box.style.display = 'none';
        this.leaveButton.style.display = 'none';
        this.leaveOffered = false;
        console.log('[online] connection back: the race goes on');
      }
      return;
    }
    if (this.shownSinceMs === null) {
      this.shownSinceMs = now;
      this.timesShown++;
      this.box.style.display = '';
      console.log(`[online] connection lost: nothing from the match for ${Math.round(waitingMs)} ms, reconnecting`);
    }
    if (!this.leaveOffered && waitingMs >= OFFER_LEAVE_AFTER_MS) {
      this.leaveOffered = true;
      this.leaveButton.style.display = '';
    }
    this.line.textContent = `Reconnecting... ${Math.floor(waitingMs / 1000)} s`;
  }

  private leave() {
    if (this.left) return;
    this.left = true;
    console.log('[online] connection lost: the player returns to the lobby');
    this.onLeave();
  }

  remove(): void {
    window.removeEventListener('keydown', this.onKey);
    this.box.remove();
  }
}
