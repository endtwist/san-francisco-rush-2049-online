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
 * Keys and buttons follow player 1's controls (controls.ts, the CONTROLS screen). Keys: START's keys (Return by default) or Escape open
 * it; up / down (the Up / Down and Gas / Brake keys, and the arrows) move, Select's and START's keys or Space choose, Back's keys or
 * Escape go back. Player 1's gamepad: START opens and closes it, the D-pad or the left stick moves, Select chooses, Back goes back.
 * The pointer works on its buttons.
 */
import { packInput, unpackInput, type PackedInput } from '../../../../online/lib/protocol/types.js';
import { actionHeld, inputValue, pageControls, type ActionId, type PageControls } from './controls.js';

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

type MenuKey = 'open' | 'up' | 'down' | 'choose' | 'back';
/** The keys of each menu move: player 1's bound keys, and the ones a menu always has. */
const MENU_KEYS: Record<MenuKey, { actions: ActionId[]; always: string[] }> = {
  open: { actions: ['start'], always: ['Escape'] },
  up: { actions: ['up', 'gas', 'd_up'], always: ['ArrowUp'] },
  down: { actions: ['down', 'brake', 'd_down'], always: ['ArrowDown'] },
  choose: { actions: ['a', 'start'], always: ['Space'] },
  back: { actions: ['b'], always: ['Escape'] },
};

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
  private padHeld = new Set<MenuKey>();
  private readonly page: PageControls = pageControls();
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

  /** Whether a key code makes this menu move (player 1's keys bound to its controls, or one it always has). */
  private menuKey(move: MenuKey, code: string): boolean {
    const keys = this.page.controls.player(0).keys;
    return MENU_KEYS[move].always.includes(code) || MENU_KEYS[move].actions.some((a) => keys[a].includes('key:' + code));
  }

  /** Window keydown, capture phase: the keys the menu takes never reach the race pad (local-pad.ts) or the game. */
  private key(e: KeyboardEvent): void {
    if (this.removed || this.options.settingsOpen()) return;
    if (!this.opened) {
      if (!this.menuKey('open', e.code) || e.repeat || !this.options.available()) return;
      e.preventDefault();
      e.stopImmediatePropagation();
      this.open();
      return;
    }
    e.preventDefault();
    e.stopImmediatePropagation();
    const up = this.menuKey('up', e.code);
    const down = this.menuKey('down', e.code) || e.code === 'Tab';
    if (e.repeat && !up && !down) return;
    if (up) this.select(this.selected - 1);
    else if (down) this.select(this.selected + (e.shiftKey && e.code === 'Tab' ? -1 : 1));
    else if (this.menuKey('choose', e.code)) this.choose(this.selected);
    else if (this.menuKey('back', e.code)) this.back();
  }

  /** Player 1's gamepad, once a display frame: its press edges drive the menu. */
  private pollPad(): void {
    if (this.removed) return;
    this.padTimer = requestAnimationFrame(() => this.pollPad());
    const state = this.page.devices(0);
    if (!state.pad) {
      this.padHeld.clear();
      return;
    }
    const pad = { keys: { has: () => false }, pad: state.pad };
    const c = this.page.controls.player(0);
    const down = new Set<MenuKey>();
    const stickY = state.pad.axes[1] ?? 0;
    if (actionHeld(c, 'start', pad, ['pad'])) down.add('open');
    if (actionHeld(c, 'd_up', pad, ['pad']) || c.pad.up.some((i) => inputValue(i, pad) > 0.6) || stickY < -0.6) down.add('up');
    if (actionHeld(c, 'd_down', pad, ['pad']) || c.pad.down.some((i) => inputValue(i, pad) > 0.6) || stickY > 0.6) down.add('down');
    if (actionHeld(c, 'a', pad, ['pad'])) down.add('choose');
    if (actionHeld(c, 'b', pad, ['pad'])) down.add('back');
    const pressed = (m: MenuKey) => down.has(m) && !this.padHeld.has(m);
    if (!this.options.settingsOpen()) {
      if (!this.opened) {
        if (pressed('open')) this.open();
      } else if (pressed('open')) this.close();
      else if (pressed('up')) this.select(this.selected - 1);
      else if (pressed('down')) this.select(this.selected + 1);
      else if (pressed('choose')) this.choose(this.selected);
      else if (pressed('back')) this.back();
    }
    this.padHeld = down;
  }
}
