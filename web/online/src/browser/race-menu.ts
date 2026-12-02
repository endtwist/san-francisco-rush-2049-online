/**
 * The race menu of an online match: what START (or Escape) opens on this page only. An online race never pauses: START is kept out of
 * the match's input stream (withoutPause), so the game's own pause menu, which would stop the race for every seat and give its
 * CONTINUE / RESTART / QUIT to one player, never opens. This menu is drawn over the race, which runs on underneath:
 *   RESUME      back to the race;
 *   SETTINGS    the site's settings panel (web/shell/site.js RushSite.openSettings);
 *   LEAVE RACE  asks first, then leaves the match (the page's leave: the lobby hears that this game left the race, and the others' peers
 *               see the seat drop as for a lost connection: a drone takes the car over, and the results show the seat as DNF).
 * While it is open the page's car gets the neutral pad (isOpen), so it coasts.
 * A spectator's menu (options.spectating) is RESUME, SETTINGS, BACK TO LOBBY: the race is not this page's, so leaving asks nothing.
 *
 * Keys: Enter / Escape open it; up / down (or W / S) move, Enter / Space / X choose, Escape / Backspace go back. A "standard" gamepad:
 * START opens and closes it, the D-pad or the left stick moves, A chooses, B goes back. The pointer works on its buttons.
 */
import { packInput, unpackInput, type PackedInput } from '../../../../online/lib/protocol/types.js';

/** The pad's START bit (local-pad.ts N64.START): the game's pause button. */
export const PAUSE_BUTTON = 0x1000;

/** The pad without START: what an online race sends, so that no seat can open the game's pause (it would stop the race for all). */
export function withoutPause(input: PackedInput): PackedInput {
  const { buttons, x, y } = unpackInput(input);
  return buttons & PAUSE_BUTTON ? packInput(buttons & ~PAUSE_BUTTON, x, y) : input;
}

type View = 'menu' | 'confirm';

interface Choice {
  label: string;
  act: () => void;
}

/** The menu's state, for tests (window.rushOnline.raceMenu). */
export interface RaceMenuState {
  open: boolean;
  view: View;
  selected: string;
  timesOpened: number;
}

export interface RaceMenuOptions {
  /** Open the site's settings panel over the menu (closing it comes back to the menu). */
  openSettings: () => void;
  /** Whether the site's settings panel is up (the menu then leaves the keys to it). */
  settingsOpen: () => boolean;
  /** The player confirmed LEAVE RACE. */
  leave: () => void;
  /** Whether the menu may open now (not while the "connection lost" notice is up: its Escape is its own). */
  available: () => boolean;
  /** A spectator's menu: BACK TO LOBBY (leave) in place of LEAVE RACE, without the question. */
  spectating?: boolean;
}

const MENU_KEYS_OPEN = new Set(['Enter', 'NumpadEnter', 'Escape']);
const PAD = { A: 0, B: 1, START: 9, UP: 12, DOWN: 13 } as const;

export class RaceMenu {
  private readonly root: HTMLDivElement;
  private readonly title: HTMLHeadingElement;
  private readonly note: HTMLParagraphElement;
  private readonly list: HTMLDivElement;
  private view: View = 'menu';
  private choices: Choice[] = [];
  private buttons: HTMLButtonElement[] = [];
  private selected = 0;
  private opened = false;
  private timesOpened = 0;
  private padHeld = new Set<number>();
  private padTimer = 0;
  private removed = false;
  private readonly onKey = (e: KeyboardEvent) => this.key(e);

  constructor(
    parent: HTMLElement,
    private readonly options: RaceMenuOptions,
  ) {
    this.root = document.createElement('div');
    this.root.className = 'race-menu';
    this.root.hidden = true;
    const panel = document.createElement('div');
    panel.className = 'race-menu-panel frame';
    panel.setAttribute('role', 'dialog');
    panel.setAttribute('aria-modal', 'false');
    panel.setAttribute('aria-labelledby', 'race-menu-title');
    this.title = document.createElement('h2');
    this.title.id = 'race-menu-title';
    this.note = document.createElement('p');
    this.note.className = 'race-menu-note';
    this.list = document.createElement('div');
    this.list.className = 'race-menu-list';
    panel.append(this.title, this.note, this.list);
    this.root.append(panel);
    parent.append(this.root);
    window.addEventListener('keydown', this.onKey, true);
    this.pollPad();
  }

  /** Whether the menu is up: the page's car then gets the neutral pad. */
  get isOpen(): boolean {
    return this.opened;
  }

  get state(): RaceMenuState {
    return { open: this.opened, view: this.view, selected: this.choices[this.selected]?.label ?? '', timesOpened: this.timesOpened };
  }

  open(): void {
    if (this.opened || this.removed || !this.options.available()) return;
    this.opened = true;
    this.timesOpened++;
    this.root.hidden = false;
    this.show('menu');
    console.log('[online] race menu open (the race goes on)');
  }

  close(): void {
    if (!this.opened) return;
    this.opened = false;
    this.root.hidden = true;
    console.log('[online] race menu closed');
  }

  remove(): void {
    this.removed = true;
    this.close();
    window.removeEventListener('keydown', this.onKey, true);
    cancelAnimationFrame(this.padTimer);
    this.root.remove();
  }

  private show(view: View): void {
    this.view = view;
    if (view === 'menu' && this.options.spectating) {
      this.title.textContent = 'Spectating';
      this.note.textContent = 'The race goes on while this menu is open.';
      this.choices = [
        { label: 'Resume', act: () => this.close() },
        { label: 'Settings', act: () => this.options.openSettings() },
        { label: 'Back to lobby', act: () => this.leave() },
      ];
    } else if (view === 'menu') {
      this.title.textContent = 'Race';
      this.note.textContent = 'The race goes on while this menu is open.';
      this.choices = [
        { label: 'Resume', act: () => this.close() },
        { label: 'Settings', act: () => this.options.openSettings() },
        { label: 'Leave race', act: () => this.show('confirm') },
      ];
    } else {
      this.title.textContent = 'Leave race?';
      this.note.textContent = 'A drone drives your car to the end, and you are listed as DNF. You go back to the room.';
      this.choices = [
        { label: 'Stay', act: () => this.show('menu') },
        { label: 'Leave race', act: () => this.leave() },
      ];
    }
    this.list.replaceChildren();
    this.buttons = this.choices.map((c, i) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'button race-menu-choice';
      b.textContent = c.label;
      b.addEventListener('click', () => this.choose(i));
      b.addEventListener('pointerenter', () => this.select(i));
      this.list.append(b);
      return b;
    });
    this.select(0);
  }

  private select(i: number): void {
    this.selected = (i + this.choices.length) % this.choices.length;
    this.buttons.forEach((b, k) => b.classList.toggle('selected', k === this.selected));
    this.buttons[this.selected]?.focus({ preventScroll: true });
  }

  private choose(i: number): void {
    this.select(i);
    this.choices[this.selected]?.act();
  }

  private back(): void {
    if (this.view === 'confirm') this.show('menu');
    else this.close();
  }

  private leave(): void {
    this.close();
    console.log(this.options.spectating ? '[online] race menu: back to the lobby (spectating)' : '[online] race menu: the player leaves the race');
    this.options.leave();
  }

  /** Window keydown, capture phase: the keys the menu takes never reach the race pad (local-pad.ts) or the game. */
  private key(e: KeyboardEvent): void {
    if (this.removed || this.options.settingsOpen()) return;
    if (!this.opened) {
      if (!MENU_KEYS_OPEN.has(e.code) || e.repeat || !this.options.available()) return;
      e.preventDefault();
      e.stopImmediatePropagation();
      this.open();
      return;
    }
    e.preventDefault();
    e.stopImmediatePropagation();
    if (e.repeat && !['ArrowUp', 'ArrowDown', 'KeyW', 'KeyS'].includes(e.code)) return;
    switch (e.code) {
      case 'ArrowUp':
      case 'KeyW':
        this.select(this.selected - 1);
        break;
      case 'ArrowDown':
      case 'KeyS':
      case 'Tab':
        this.select(this.selected + (e.shiftKey && e.code === 'Tab' ? -1 : 1));
        break;
      case 'Enter':
      case 'NumpadEnter':
      case 'Space':
      case 'KeyX':
        this.choose(this.selected);
        break;
      case 'Escape':
      case 'Backspace':
        this.back();
        break;
    }
  }

  /** The first "standard" gamepad, once a display frame: its press edges drive the menu. */
  private pollPad(): void {
    if (this.removed) return;
    this.padTimer = requestAnimationFrame(() => this.pollPad());
    const pad = firstStandardPad();
    if (!pad) {
      this.padHeld.clear();
      return;
    }
    const down = new Set<number>();
    pad.buttons.forEach((b, i) => b?.pressed && down.add(i));
    const stickY = pad.axes[1] ?? 0;
    if (stickY < -0.6) down.add(PAD.UP);
    if (stickY > 0.6) down.add(PAD.DOWN);
    const pressed = (i: number) => down.has(i) && !this.padHeld.has(i);
    if (!this.options.settingsOpen()) {
      if (!this.opened) {
        if (pressed(PAD.START)) this.open();
      } else if (pressed(PAD.START)) this.close();
      else if (pressed(PAD.UP)) this.select(this.selected - 1);
      else if (pressed(PAD.DOWN)) this.select(this.selected + 1);
      else if (pressed(PAD.A)) this.choose(this.selected);
      else if (pressed(PAD.B)) this.back();
    }
    this.padHeld = down;
  }
}

function firstStandardPad(): Gamepad | null {
  const pads = typeof navigator !== 'undefined' && navigator.getGamepads ? navigator.getGamepads() : [];
  for (const p of pads) if (p && p.connected && p.mapping === 'standard') return p;
  return null;
}
