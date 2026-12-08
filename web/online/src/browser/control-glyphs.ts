/**
 * The prompts of an input (controls.ts Input): Kenney's Input Prompts (CC0) in web/shell/prompts.svg, written by
 * web/tools/input_prompts.py, as the site's controls help shows them (web/shell/site.css .glyph). A key the pack has no glyph for is
 * a keycap with its name.
 */
import { isAxis, type Input } from './controls.js';

export interface Glyph {
  /** The prompts.svg symbol, or null: a keycap with `name` on it. */
  symbol: string | null;
  /** The input's name, for the tooltip, the screen reader and the keycap. */
  name: string;
  wide?: boolean;
}

const KEY_SYMBOLS: Record<string, string> = {
  ArrowUp: 'key-up',
  ArrowDown: 'key-down',
  ArrowLeft: 'key-left',
  ArrowRight: 'key-right',
  Space: 'key-space',
  Enter: 'key-enter',
  NumpadEnter: 'key-numpad-enter',
  Escape: 'key-escape',
  Backspace: 'key-backspace',
  Tab: 'key-tab',
  ShiftLeft: 'key-shift',
  ShiftRight: 'key-shift',
  ControlLeft: 'key-ctrl',
  ControlRight: 'key-ctrl',
  AltLeft: 'key-alt',
  AltRight: 'key-alt',
  CapsLock: 'key-capslock',
  Delete: 'key-delete',
  Insert: 'key-insert',
  Home: 'key-home',
  End: 'key-end',
  PageUp: 'key-page-up',
  PageDown: 'key-page-down',
  Minus: 'key-minus',
  Equal: 'key-equals',
  BracketLeft: 'key-bracket-open',
  BracketRight: 'key-bracket-close',
  Semicolon: 'key-semicolon',
  Quote: 'key-apostrophe',
  Comma: 'key-comma',
  Period: 'key-period',
  Slash: 'key-slash',
  Backslash: 'key-backslash',
  Backquote: 'key-tilde',
  NumpadAdd: 'key-numpad-plus',
  NumpadMultiply: 'key-asterisk',
};
const WIDE_KEYS = new Set(['Space', 'Enter', 'Backspace', 'Tab', 'ShiftLeft', 'ShiftRight', 'CapsLock', 'NumpadEnter']);

const KEY_NAMES: Record<string, string> = {
  ArrowUp: 'Up arrow',
  ArrowDown: 'Down arrow',
  ArrowLeft: 'Left arrow',
  ArrowRight: 'Right arrow',
  Enter: 'Return',
  NumpadEnter: 'Keypad Enter',
  Escape: 'Esc',
  ShiftLeft: 'Left Shift',
  ShiftRight: 'Right Shift',
  ControlLeft: 'Left Ctrl',
  ControlRight: 'Right Ctrl',
  AltLeft: 'Left Alt',
  AltRight: 'Right Alt',
  Backquote: '`',
  Minus: '-',
  Equal: '=',
  BracketLeft: '[',
  BracketRight: ']',
  Semicolon: ';',
  Quote: "'",
  Comma: ',',
  Period: '.',
  Slash: '/',
  Backslash: '\\',
  IntlBackslash: '\\',
};

/** A key's name from its KeyboardEvent.code: KeyW -> W, Digit1 -> 1, Numpad4 -> Num 4. */
export function keyName(code: string): string {
  if (KEY_NAMES[code]) return KEY_NAMES[code];
  let m = /^Key([A-Z])$/.exec(code);
  if (m) return m[1];
  m = /^Digit(\d)$/.exec(code);
  if (m) return m[1];
  m = /^Numpad(.+)$/.exec(code);
  if (m) return 'Num ' + ({ Add: '+', Subtract: '-', Multiply: '*', Divide: '/', Decimal: '.' }[m[1]] ?? m[1]);
  return code;
}

const BUTTON_GLYPHS: Record<number, [string, string]> = {
  0: ['pad-a', 'A'],
  1: ['pad-b', 'B'],
  2: ['pad-x', 'X'],
  3: ['pad-y', 'Y'],
  4: ['pad-lb', 'LB'],
  5: ['pad-rb', 'RB'],
  6: ['pad-lt', 'LT'],
  7: ['pad-rt', 'RT'],
  8: ['pad-view', 'View'],
  9: ['pad-menu', 'Menu'],
  10: ['pad-stick-l-press', 'Left stick press'],
  11: ['pad-stick-r-press', 'Right stick press'],
  12: ['pad-dpad-up', 'D-pad up'],
  13: ['pad-dpad-down', 'D-pad down'],
  14: ['pad-dpad-left', 'D-pad left'],
  15: ['pad-dpad-right', 'D-pad right'],
  16: ['pad-guide', 'Guide'],
};
const AXIS_GLYPHS: Record<string, [string, string]> = {
  '0-': ['pad-stick-l-left', 'Left stick left'],
  '0+': ['pad-stick-l-right', 'Left stick right'],
  '1-': ['pad-stick-l-up', 'Left stick up'],
  '1+': ['pad-stick-l-down', 'Left stick down'],
  '2-': ['pad-stick-r-left', 'Right stick left'],
  '2+': ['pad-stick-r-right', 'Right stick right'],
  '3-': ['pad-stick-r-up', 'Right stick up'],
  '3+': ['pad-stick-r-down', 'Right stick down'],
};

export function glyphOf(input: Input): Glyph {
  if (input.startsWith('key:')) {
    const code = input.slice(4);
    let symbol = KEY_SYMBOLS[code] ?? null;
    const letter = /^Key([A-Z])$/.exec(code) ?? /^Digit(\d)$/.exec(code);
    if (letter) symbol = 'key-' + letter[1].toLowerCase();
    const fn = /^F([1-9]|1[0-2])$/.exec(code);
    if (fn) symbol = 'key-f' + fn[1];
    return { symbol, name: keyName(code), wide: WIDE_KEYS.has(code) };
  }
  if (isAxis(input)) {
    const [symbol, name] = AXIS_GLYPHS[input.slice(5)] ?? [null, 'Axis ' + input.slice(5)];
    return { symbol, name };
  }
  const index = Number(input.slice(7));
  const [symbol, name] = BUTTON_GLYPHS[index] ?? [null, 'Button ' + index];
  return { symbol, name };
}

/** The glyph as an element: the prompts.svg symbol, or a keycap. */
export function glyphElement(input: Input): Element {
  const g = glyphOf(input);
  if (!g.symbol) {
    const cap = document.createElement('span');
    cap.className = 'keycap';
    cap.textContent = g.name;
    cap.title = g.name;
    return cap;
  }
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('class', 'glyph' + (g.wide ? ' glyph-wide' : ''));
  svg.setAttribute('role', 'img');
  svg.setAttribute('aria-label', g.name);
  const title = document.createElementNS('http://www.w3.org/2000/svg', 'title');
  title.textContent = g.name;
  const use = document.createElementNS('http://www.w3.org/2000/svg', 'use');
  use.setAttribute('href', 'prompts.svg#' + g.symbol);
  svg.append(title, use);
  return svg;
}
