/**
 * The CONTROLS screen: the four players' keys and gamepad buttons (controls.ts), in the site's settings overlay (web/shell/index.html
 * #settings, site.css). Reached from the settings panel's Controls section ("Customize"). Choose a player; click a control's key or
 * button (or its +), then press the new key, or the new gamepad button or stick direction. A key or button another control already
 * has is named, with Swap / Cancel. A control can have up to four keys and four buttons; x removes one. "Reset to defaults" is per
 * player. The game gets the neutral pad while this screen is up.
 *
 * Also the controls summary the site shows (the F1 card and the settings panel): player 1's current keys and buttons.
 *
 * installControls (the page's start, web/shell/shell.js) hands the game its ports (Module.webPadsPoll / webPad) and the site its
 * screen and summary (RushSite.setControls).
 */
import { glyphElement, glyphOf } from './control-glyphs.js';
import { padTrace } from './local-pad.js';
import {
  ACTION_INFO,
  ACTIONS,
  connectedPads,
  inputValue,
  isAxis,
  MAX_BINDINGS,
  pageControls,
  PLAYERS,
  PortsReader,
  RESERVED_KEYS,
  type ActionId,
  type Conflict,
  type Device,
  type Input,
  type PageControls,
} from './controls.js';

type Listening = { player: number; action: ActionId; device: Device; replacing?: Input };
type Pending = Listening & { input: Input; conflicts: Conflict[] };

const GROUPS: ActionInfoGroup[] = ['Driving', 'Menus', 'Buttons', 'D-pad'];
type ActionInfoGroup = (typeof ACTION_INFO)[ActionId]['group'];
const actionName = (a: ActionId) => ACTION_INFO[a].label;
const playerName = (p: number) => `P${p + 1}`;

function el<K extends keyof HTMLElementTagNameMap>(tag: K, className?: string, text?: string): HTMLElementTagNameMap[K] {
  const e = document.createElement(tag);
  if (className) e.className = className;
  if (text !== undefined) e.textContent = text;
  return e;
}

export class ControlsScreen {
  readonly root: HTMLDivElement;
  private player = 0;
  private listening: Listening | null = null;
  private pending: Pending | null = null;
  private message = '';
  private padBaseline: { buttons: boolean[]; axes: number[] } | null = null;
  private padTimer = 0;
  private readonly tabs: HTMLButtonElement[] = [];
  private readonly devicesLine: HTMLParagraphElement;
  private readonly grid: HTMLDivElement;
  private readonly prompt: HTMLDivElement;
  private readonly resetButton: HTMLButtonElement;
  private readonly storageNote: HTMLSpanElement;
  private shown = false;

  constructor(
    private readonly page: PageControls,
    private readonly opts: { back(): void; close(): void },
  ) {
    this.root = el('div', 'panel frame controls-panel');
    this.root.setAttribute('role', 'dialog');
    this.root.setAttribute('aria-modal', 'true');
    this.root.setAttribute('aria-labelledby', 'controls-title');
    this.root.hidden = true;

    const head = el('header', 'panel-head');
    const back = el('button', 'icon-button');
    back.type = 'button';
    back.id = 'controls-back';
    back.setAttribute('aria-label', 'Back to settings');
    back.innerHTML = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M15 5l-7 7 7 7"/></svg>';
    back.addEventListener('click', () => this.opts.back());
    const title = el('h2', '', 'Controls');
    title.id = 'controls-title';
    const close = el('button', 'icon-button');
    close.type = 'button';
    close.setAttribute('aria-label', 'Close');
    close.innerHTML = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M6 6l12 12M18 6 6 18"/></svg>';
    close.addEventListener('click', () => this.opts.close());
    const titleWrap = el('div', 'controls-title');
    titleWrap.append(back, title);
    head.append(titleWrap, close);

    const bar = el('div', 'controls-bar');
    const seg = el('div', 'segmented controls-players');
    seg.setAttribute('role', 'tablist');
    seg.setAttribute('aria-label', 'Player');
    for (let p = 0; p < PLAYERS; p++) {
      const b = el('button', '', playerName(p));
      b.type = 'button';
      b.setAttribute('role', 'tab');
      b.dataset.player = String(p);
      b.addEventListener('click', () => this.choosePlayer(p));
      this.tabs.push(b);
      seg.append(b);
    }
    this.devicesLine = el('p', 'controls-devices');
    bar.append(seg, this.devicesLine);

    this.prompt = el('div', 'controls-prompt');
    this.prompt.setAttribute('role', 'status');
    this.prompt.setAttribute('aria-live', 'polite');

    this.grid = el('div', 'remap');
    this.grid.setAttribute('role', 'table');
    this.grid.setAttribute('aria-label', 'Controls');

    const foot = el('footer', 'controls-foot');
    this.resetButton = el('button', 'button button-small', 'Reset to defaults');
    this.resetButton.type = 'button';
    this.resetButton.id = 'controls-reset';
    this.resetButton.addEventListener('click', () => {
      this.stopListening();
      this.page.controls.reset(this.player);
      this.say(`${playerName(this.player)}'s controls are back to the defaults.`);
    });
    this.storageNote = el('span', 'controls-storage');
    const done = el('button', 'button button-small', 'Done');
    done.type = 'button';
    done.addEventListener('click', () => this.opts.back());
    foot.append(this.resetButton, this.storageNote, done);

    this.root.append(head, bar, this.prompt, this.grid, foot);
    this.page.controls.subscribe(() => this.render());
    window.addEventListener('gamepadconnected', () => this.shown && this.render());
    window.addEventListener('gamepaddisconnected', () => this.shown && this.render());
    // a click anywhere but on a binding cancels the wait for a key
    this.root.addEventListener('pointerdown', (e) => {
      if (this.listening && !(e.target as Element).closest('.chip, .chip-add')) this.stopListening();
    });
  }

  show(): void {
    this.shown = true;
    this.page.suspended = true;
    this.root.hidden = false;
    this.render();
    (this.tabs[this.player] ?? this.root).focus({ preventScroll: true });
  }

  hide(): void {
    this.stopListening();
    this.pending = null;
    this.message = '';
    this.shown = false;
    this.page.suspended = false;
    this.root.hidden = true;
  }

  get isShown(): boolean {
    return this.shown;
  }

  /** The state, for tests (window.rushControls.screen). */
  get state(): { shown: boolean; player: number; listening: Listening | null; pending: Pending | null; message: string } {
    return { shown: this.shown, player: this.player, listening: this.listening, pending: this.pending, message: this.message };
  }

  /** A key pressed while the settings overlay is up (site.js): true when this screen took it. */
  key(e: KeyboardEvent): boolean {
    if (!this.shown) return false;
    if (this.listening?.device === 'keys') {
      if (e.repeat) return true;
      if (e.code === 'Escape') {
        this.stopListening();
        this.say('No change.');
        return true;
      }
      if (RESERVED_KEYS.has(e.code)) {
        this.say(`${glyphOf('key:' + e.code).name} is kept by the page. Press another key.`);
        return true;
      }
      this.captured('key:' + e.code);
      return true;
    }
    if (e.code === 'Escape') {
      if (this.listening || this.pending) {
        this.stopListening();
        this.pending = null;
        this.say('No change.');
      } else this.opts.back();
      return true;
    }
    return false;
  }

  private choosePlayer(p: number): void {
    this.stopListening();
    this.pending = null;
    this.message = '';
    this.player = p;
    this.render();
  }

  private say(text: string): void {
    this.message = text;
    this.render();
  }

  private listen(l: Listening): void {
    this.stopListening();
    this.pending = null;
    this.listening = l;
    const what = l.device === 'keys' ? 'Press a key' : 'Press a button or move a stick';
    this.message = `${what} for ${actionName(l.action).toUpperCase()} (${playerName(l.player)}). Esc cancels.`;
    if (l.device === 'pad') {
      this.padBaseline = null;
      this.pollPad();
    }
    this.render();
  }

  private stopListening(): void {
    cancelAnimationFrame(this.padTimer);
    this.padBaseline = null;
    if (this.listening) {
      this.listening = null;
      this.render();
    }
  }

  /** The gamepad's first new press while listening: a button, a trigger past half way or a stick half past 0.6, held at the start or not. */
  private pollPad(): void {
    const l = this.listening;
    if (!l || l.device !== 'pad') return;
    this.padTimer = requestAnimationFrame(() => this.pollPad());
    const pad = connectedPads()[l.player];
    if (!pad) return;
    const buttons = pad.buttons.map((b, i) => (i === 6 || i === 7 ? b.value > 0.5 : b.pressed));
    const axes = pad.axes.map((v) => v);
    const base = this.padBaseline;
    if (!base) {
      this.padBaseline = { buttons, axes };
      return;
    }
    for (let i = 0; i < buttons.length; i++) {
      if (buttons[i] && !base.buttons[i]) return this.captured('button:' + i);
      if (!buttons[i]) base.buttons[i] = false;
    }
    for (let i = 0; i < Math.min(axes.length, 16); i++) {
      const v = axes[i];
      if (Math.abs(v) > 0.6 && Math.abs(base.axes[i] ?? 0) < 0.3) return this.captured(`axis:${i}${v < 0 ? '-' : '+'}`);
      if (Math.abs(v) < 0.3) base.axes[i] = 0;
    }
  }

  private captured(input: Input): void {
    const l = this.listening;
    if (!l) return;
    this.stopListening();
    const result = this.page.controls.bind(l.player, l.action, input, { replacing: l.replacing });
    const name = glyphOf(input).name;
    if (result.ok) {
      this.say(`${actionName(l.action)}: ${name}.`);
      return;
    }
    if (result.reason === 'conflict') {
      this.pending = { ...l, input, conflicts: result.conflicts };
      this.render();
      return;
    }
    this.say(result.reason === 'full' ? `${actionName(l.action)} has ${MAX_BINDINGS} already: remove one first.` : `${name} is kept by the page.`);
  }

  private resolve(swap: boolean): void {
    const p = this.pending;
    this.pending = null;
    if (!p) return;
    if (!swap) {
      this.say('No change.');
      return;
    }
    this.page.controls.bind(p.player, p.action, p.input, { replacing: p.replacing, resolve: 'swap' });
    const name = glyphOf(p.input).name;
    const moved = p.conflicts.map((c) => (c.player === p.player ? actionName(c.action) : `${playerName(c.player)} ${actionName(c.action)}`)).join(', ');
    this.say(`${actionName(p.action)}: ${name}. ${p.replacing && p.conflicts.every((c) => c.player === p.player) ? `${moved} takes ${glyphOf(p.replacing).name}.` : `Taken from ${moved}.`}`);
  }

  private render(): void {
    if (!this.shown) return;
    const controls = this.page.controls;
    this.tabs.forEach((b, p) => {
      b.setAttribute('aria-checked', String(p === this.player));
      b.setAttribute('aria-selected', String(p === this.player));
    });
    const pad = connectedPads()[this.player];
    this.devicesLine.replaceChildren();
    const kb = el('span', 'device', this.player === 0 ? 'Keyboard' : 'Keyboard: the keys bound here');
    const gp = el('span', 'device' + (pad ? ' on' : ''), pad ? `Gamepad ${this.player + 1}: ${pad.id.replace(/\s*\(.*\)\s*$/, '') || 'connected'}` : `Gamepad ${this.player + 1}: not connected`);
    this.devicesLine.append(kb, gp);

    // the prompt: a conflict to answer, else the last message
    this.prompt.replaceChildren();
    this.prompt.classList.toggle('active', !!(this.pending || this.listening));
    if (this.pending) {
      const p = this.pending;
      const who = p.conflicts.map((c) => (c.player === p.player ? actionName(c.action).toUpperCase() : `${playerName(c.player)}'s ${actionName(c.action).toUpperCase()}`)).join(' and ');
      const text = el('span', '', `${glyphOf(p.input).name} is already ${who}.`);
      const swap = el('button', 'button button-small', p.replacing && p.conflicts.every((c) => c.player === p.player) ? 'Swap' : 'Move here');
      swap.type = 'button';
      swap.id = 'controls-swap';
      swap.addEventListener('click', () => this.resolve(true));
      const cancel = el('button', 'button button-small', 'Cancel');
      cancel.type = 'button';
      cancel.addEventListener('click', () => this.resolve(false));
      this.prompt.append(text, swap, cancel);
    } else {
      this.prompt.textContent = this.message || 'Click a key or button to change it, or + to add one.';
    }

    // the table
    this.grid.replaceChildren();
    const head = el('div', 'remap-row remap-head');
    head.setAttribute('role', 'row');
    for (const h of ['', 'Keyboard', 'Gamepad']) {
      const c = el('div', 'remap-cell', h);
      c.setAttribute('role', 'columnheader');
      head.append(c);
    }
    this.grid.append(head);
    const pc = controls.player(this.player);
    for (const group of GROUPS) {
      const g = el('div', 'remap-group', group);
      g.setAttribute('role', 'row');
      this.grid.append(g);
      for (const action of ACTIONS) {
        const info = ACTION_INFO[action];
        if (info.group !== group) continue;
        const row = el('div', 'remap-row');
        row.setAttribute('role', 'row');
        row.dataset.action = action;
        const label = el('div', 'remap-cell remap-action');
        label.setAttribute('role', 'rowheader');
        label.append(el('span', 'remap-label', info.label), el('span', 'remap-n64', info.n64));
        row.append(label, this.cell(action, 'keys', pc.keys[action]), this.cell(action, 'pad', pc.pad[action]));
        this.grid.append(row);
      }
    }
    this.resetButton.textContent = `Reset ${playerName(this.player)} to defaults`;
    this.resetButton.disabled = controls.isDefault(this.player);
    this.storageNote.textContent = controls.saved ? 'Saved in this browser.' : 'This browser keeps no settings: they last until the page closes.';
  }

  private cell(action: ActionId, device: Device, inputs: Input[]): HTMLDivElement {
    const cell = el('div', 'remap-cell remap-bindings');
    cell.setAttribute('role', 'cell');
    cell.dataset.device = device;
    const l = this.listening;
    const waitingHere = (replacing?: Input) => !!l && l.action === action && l.device === device && l.player === this.player && l.replacing === replacing;
    for (const input of inputs) {
      const chip = el('span', 'chip-wrap');
      const b = el('button', 'chip' + (waitingHere(input) ? ' waiting' : ''));
      b.type = 'button';
      b.dataset.input = input;
      const name = glyphOf(input).name;
      b.title = `${ACTION_INFO[action].label}: ${name}. Click to change.`;
      b.setAttribute('aria-label', `${ACTION_INFO[action].label}: ${name}. Change`);
      if (waitingHere(input)) b.append(el('span', 'chip-wait', device === 'keys' ? 'Press a key' : 'Press a button'));
      else b.append(glyphElement(input));
      b.addEventListener('click', () => this.listen({ player: this.player, action, device, replacing: input }));
      const x = el('button', 'chip-remove');
      x.type = 'button';
      x.setAttribute('aria-label', `Remove ${name} from ${ACTION_INFO[action].label}`);
      x.title = 'Remove';
      x.textContent = '×';
      x.addEventListener('click', () => {
        this.stopListening();
        this.page.controls.unbind(this.player, action, input);
        this.say(`${ACTION_INFO[action].label}: ${name} removed.`);
      });
      chip.append(b, x);
      cell.append(chip);
    }
    if (inputs.length < MAX_BINDINGS) {
      const add = el('button', 'chip-add' + (waitingHere(undefined) ? ' waiting' : ''));
      add.type = 'button';
      add.dataset.add = device;
      add.setAttribute('aria-label', `Add a ${device === 'keys' ? 'key' : 'button'} for ${ACTION_INFO[action].label}`);
      add.title = `Add a ${device === 'keys' ? 'key' : 'button'}`;
      if (waitingHere(undefined)) add.append(el('span', 'chip-wait', device === 'keys' ? 'Press a key' : 'Press a button'));
      else add.textContent = inputs.length ? '+' : device === 'keys' ? '+ key' : '+ button';
      add.addEventListener('click', () => this.listen({ player: this.player, action, device }));
      cell.append(add);
    }
    return cell;
  }
}

// ---- the controls summary (the F1 card, the settings panel): player 1's controls in the site's help table

const SUMMARY: [string, ActionId[]][] = [
  ['Steer', ['steer_left', 'steer_right']],
  ['Gas', ['gas']],
  ['Brake', ['brake']],
  ['Wings', ['z']],
  ['Pause', ['start']],
  ['Select', ['a']],
  ['Back', ['b']],
];

function summaryCell(inputs: Input[][]): HTMLDivElement {
  const cell = el('div', 'keys');
  // steering: the left and right of each binding side by side; one stick for a stick's two halves
  const pairs: Input[][] = [];
  const width = Math.max(0, ...inputs.map((l) => l.length));
  for (let i = 0; i < Math.min(width, 2); i++) pairs.push(inputs.map((l) => l[i]).filter((x): x is Input => !!x));
  pairs.forEach((pair, i) => {
    if (i) cell.append(el('span', 'or', 'or'));
    if (pair.length === 2 && pair.every(isAxis) && pair[0].slice(5, -1) === pair[1].slice(5, -1) && pair[0] !== pair[1]) {
      const stick = pair[0].startsWith('axis:0') || pair[0].startsWith('axis:1') ? 'l' : 'r';
      const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
      svg.setAttribute('class', 'glyph');
      svg.setAttribute('aria-hidden', 'true');
      const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
      use.setAttribute('href', `prompts.svg#pad-stick-${stick}`);
      svg.append(use);
      cell.append(svg);
    } else for (const input of pair) cell.append(glyphElement(input));
  });
  if (!pairs.length) cell.append(el('span', 'or', 'none'));
  return cell;
}

export function controlsSummary(page: PageControls): HTMLDivElement {
  const grid = el('div', 'controls');
  for (const h of ['', 'Keyboard', 'Gamepad']) grid.append(el('div', 'head', h));
  const pc = page.controls.player(0);
  for (const [label, actions] of SUMMARY) {
    grid.append(el('div', 'action', label), summaryCell(actions.map((a) => pc.keys[a])), summaryCell(actions.map((a) => pc.pad[a])));
  }
  return grid;
}

// ---- the page's start

/** web/shell/site.js window.RushSite (the part the controls use). */
interface SiteControlsHooks {
  setControls(api: SiteControls): void;
}
export interface SiteControls {
  /** Player 1's controls as the help table (a new element each call); re-render on change(). */
  summary(): HTMLElement;
  /** The CONTROLS screen's panel, for the settings overlay. */
  panel: HTMLElement;
  open(): void;
  hide(): void;
  isOpen(): boolean;
  key(e: KeyboardEvent): boolean;
  subscribe(fn: () => void): () => void;
}
/** web/shell/shell.js window.RushApp (the part the controls use). */
interface AppControlsHooks {
  setPadPorts?(ports: PortsReader): void;
}

/**
 * Called once by the page (shell.js) before the game starts: the game's screens read their four ports from the player's controls
 * (Module.webPadsPoll, game.c page_pads_poll), and the site gets the CONTROLS screen. Returns the page's controls.
 */
export function installControls(app: AppControlsHooks | null, site: (SiteControlsHooks & { openSettings(): void }) | null): PageControls {
  const page = pageControls();
  const g = globalThis as unknown as { rushControls?: unknown };
  if (g.rushControls) return page;
  const ports = new PortsReader(page);
  app?.setPadPorts?.(ports);
  let screen: ControlsScreen | null = null;
  if (site && typeof document !== 'undefined') {
    const overlay = document.getElementById('settings');
    const settingsPanel = overlay?.querySelector<HTMLElement>('.panel:not(.controls-panel)') ?? null;
    const back = () => {
      screen?.hide();
      if (settingsPanel) settingsPanel.hidden = false;
      document.getElementById('settings-customize')?.focus({ preventScroll: true });
    };
    screen = new ControlsScreen(page, { back, close: () => document.getElementById('close-settings')?.click() });
    const s = screen;
    site.setControls({
      summary: () => controlsSummary(page),
      panel: s.root,
      open: () => {
        if (overlay?.hidden) site.openSettings();
        if (settingsPanel) settingsPanel.hidden = true;
        s.show();
      },
      hide: () => {
        s.hide();
        if (settingsPanel) settingsPanel.hidden = false;
      },
      isOpen: () => s.isShown,
      key: (e) => s.key(e),
      subscribe: (fn) => page.controls.subscribe(fn),
    });
  }
  g.rushControls = {
    controls: page.controls,
    ports,
    get screen() {
      return screen?.state ?? null;
    },
    /** Tests: the pads the race's LocalPad read last (local-pad.ts padTrace). */
    racePads: () => [...padTrace],
    /** Tests: the screens' four ports as last read (packInput words). */
    portPads: () => [0, 1, 2, 3].map((p) => ports.port(p)),
    /** Tests: a gamepad's pressed inputs, as the mapping reads them. */
    value: (input: Input, player = 0) => inputValue(input, page.devices(player)),
  };
  return page;
}
