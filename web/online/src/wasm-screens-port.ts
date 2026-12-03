/**
 * WasmScreensPort: the ONLINE screens' ScreensPort over the browser app's Wasm module (web/src/web_online.c). A
 * publish writes the OnlineState into the module's memory in the C layout (state-layout.ts) and hands it to
 * online_link_publish; takeActions drains online_link_take_action. The records' sizes are checked against the
 * module's own at construction, so a layout drift fails loudly instead of corrupting the screens.
 */
import { ACTION_SIZE, MATCH_SIZE, RESULTS_SIZE, STATE_SIZE, decodeAction, encodeState } from './state-layout.js';
import type { OnlineAction, OnlineState, ScreensPort } from './online-types.js';

/** The app module's exports the screens' host uses (32-bit values only: web/src/web_online.c). */
export interface ScreensModuleExports {
  HEAPU8: Uint8Array<ArrayBuffer>;
  _web_malloc(bytes: number): number;
  _web_free(ptr: number): void;
  _web_online_publish(statePtr: number): void;
  _web_online_take_action(outPtr: number): number;
  _web_online_match_pending(outPtr: number): number;
  _web_online_record_size(which: number): number;
  _web_online_open_screens(): void;
}

export class LayoutMismatchError extends Error {}

/** OnlineState, OnlineAction, OnlineMatch, OnlineResults in web_online_record_size order. */
const RECORDS: [string, number][] = [
  ['OnlineState', STATE_SIZE],
  ['OnlineAction', ACTION_SIZE],
  ['OnlineMatch', MATCH_SIZE],
  ['OnlineResults', RESULTS_SIZE],
];

export function checkRecordSizes(m: Pick<ScreensModuleExports, '_web_online_record_size'>): void {
  RECORDS.forEach(([name, size], which) => {
    const c = m._web_online_record_size(which);
    if (c !== size) throw new LayoutMismatchError(`${name}: the module's is ${c} bytes, web/online's ${size}`);
  });
}

export class WasmScreensPort implements ScreensPort {
  private readonly stateBuf: number;
  private readonly actionBuf: number;
  private readonly matchBuf: number;
  /** Actions the screens posted, for logs and tests. */
  posted = 0;

  constructor(private readonly m: ScreensModuleExports) {
    checkRecordSizes(m);
    this.stateBuf = m._web_malloc(STATE_SIZE);
    this.actionBuf = m._web_malloc(ACTION_SIZE);
    this.matchBuf = m._web_malloc(MATCH_SIZE);
  }

  publish(state: OnlineState): void {
    encodeState(state, this.m.HEAPU8, this.stateBuf);
    this.m._web_online_publish(this.stateBuf);
  }

  takeActions(): OnlineAction[] {
    const out: OnlineAction[] = [];
    while (this.m._web_online_take_action(this.actionBuf) === 1) {
      out.push(decodeAction(this.m.HEAPU8, this.actionBuf));
      this.posted++;
    }
    return out;
  }

  openScreens(): void {
    this.m._web_online_open_screens();
  }

  /** The OnlineMatch bytes of the countdown that just ended (once per request), or null. */
  takeMatchStart(): Uint8Array | null {
    if (this.m._web_online_match_pending(this.matchBuf) !== 1) return null;
    return this.m.HEAPU8.slice(this.matchBuf, this.matchBuf + MATCH_SIZE);
  }
}
