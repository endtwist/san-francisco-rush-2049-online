// web/test/remap_keys.mjs -- a remapped player 1 for the browser tests (--remap 1): the page starts with these controls in its storage
// (web/online/src/browser/controls.ts, key rush2049-controls), and every key a test presses with the default map goes to the key the
// remapped controls have for it. A page driven through its menus and races this way works only if the remapping reaches the game.
//
// The remap: Select (A) X -> F, START Return -> P, Back (B) Escape -> U, menu Up / Down and steering arrows -> T / G and , / .,
// Gas / Brake arrows -> Y / H, Wings Space -> Left Shift. The arrows, X, Return, Escape and Space then press nothing in the game
// (Escape still opens an online race's menu: the page keeps it).
export const KEY_MAP = {
  KeyX: 'KeyF',
  Enter: 'KeyP',
  Escape: 'KeyU',
  ArrowUp: 'KeyT',
  ArrowDown: 'KeyG',
  ArrowLeft: 'Comma',
  ArrowRight: 'Period',
  Space: 'ShiftLeft',
};
/** In a race: the arrows' gas and brake. */
export const RACE_KEY_MAP = { ...KEY_MAP, ArrowUp: 'KeyY', ArrowDown: 'KeyH' };

const k = (c) => 'key:' + c;
/** Player 1's controls as the page stores them: the defaults with the keys above replaced. */
export function remappedControls() {
  return {
    v: 1,
    players: [{
      keys: {
        steer_left: [k('Comma'), k('KeyA')],
        steer_right: [k('Period'), k('KeyD')],
        gas: [k('KeyY'), k('KeyW')],
        brake: [k('KeyH'), k('KeyS')],
        up: [k('KeyT'), k('KeyW')],
        down: [k('KeyG'), k('KeyS')],
        a: [k('KeyF')],
        b: [k('KeyU'), k('Backspace')],
        start: [k('KeyP'), k('NumpadEnter')],
        z: [k('ShiftLeft'), k('KeyZ')],
        l: [k('KeyQ')],
        r: [k('KeyE'), k('KeyR')],
        c_up: [k('KeyI')],
        c_down: [k('KeyK')],
        c_left: [k('KeyJ')],
        c_right: [k('KeyL')],
        d_up: [], d_down: [], d_left: [], d_right: [],
      },
    }],
  };
}

/**
 * The page starts with the remapped controls, and its keyboard presses the remapped keys: page.keyboard.down / up / press take the
 * default key and press KEY_MAP's (inRace(): RACE_KEY_MAP's).
 */
export async function useRemap(page, inRace = () => false) {
  await page.addInitScript((stored) => {
    try {
      if (!sessionStorage.getItem('remap-installed')) {
        localStorage.setItem('rush2049-controls', stored);
        sessionStorage.setItem('remap-installed', '1');
      }
    } catch (e) { /* no storage */ }
  }, JSON.stringify(remappedControls()));
  const kb = page.keyboard;
  const map = (key) => (inRace() ? RACE_KEY_MAP : KEY_MAP)[key] ?? key;
  const held = new Map();   // a key let go is the one that went down, whatever inRace says by then
  const down = kb.down.bind(kb), up = kb.up.bind(kb);
  kb.down = (key, o) => { const m = map(key); held.set(key, m); return down(m, o); };
  kb.up = (key, o) => { const m = held.get(key) ?? map(key); held.delete(key); return up(m, o); };
  kb.press = async (key, o) => { await kb.down(key); await new Promise((r) => setTimeout(r, o?.delay ?? 0)); await kb.up(key); };
}
