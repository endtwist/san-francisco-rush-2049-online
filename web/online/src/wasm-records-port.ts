/**
 * WasmRecordsPort: the records screens' RecordsPort over an app instance's Wasm module (web/src/web_online.c "the online records").
 * A publish writes the RecordsState into the module's memory in the C layout (records-layout.ts) and hands it to
 * records_link_publish; takeActions drains records_link_take_action. The records' sizes are checked against the module's own
 * at construction, so a layout drift fails loudly instead of corrupting the screens.
 */
import {
  RECORDS_ACTION_SIZE,
  RECORDS_ENTRY_SIZE,
  RECORDS_POST_SIZE,
  RECORDS_STATE_SIZE,
  decodeRecordsAction,
  encodeRecordsState,
  type RecordsAction,
  type RecordsState,
} from './records-layout.js';
import type { RecordsPort } from './records-host.js';
import { LayoutMismatchError } from './wasm-screens-port.js';

/** The app module's exports the records host uses (32-bit values only). */
export interface RecordsModuleExports {
  HEAPU8: Uint8Array<ArrayBuffer>;
  _web_malloc(bytes: number): number;
  _web_free(ptr: number): void;
  _web_records_publish(statePtr: number): void;
  _web_records_take_action(outPtr: number): number;
  _web_records_record_size(which: number): number;
  _web_records_where(): number;
}

/** RecordsState, RecordsAction, RecordsEntry, RecordsPost in web_records_record_size order. */
const RECORDS: [string, number][] = [
  ['RecordsState', RECORDS_STATE_SIZE],
  ['RecordsAction', RECORDS_ACTION_SIZE],
  ['RecordsEntry', RECORDS_ENTRY_SIZE],
  ['RecordsPost', RECORDS_POST_SIZE],
];

export function checkRecordsSizes(m: Pick<RecordsModuleExports, '_web_records_record_size'>): void {
  RECORDS.forEach(([name, size], which) => {
    const c = m._web_records_record_size(which);
    if (c !== size) throw new LayoutMismatchError(`${name}: the module's is ${c} bytes, web/online's ${size}`);
  });
}

export class WasmRecordsPort implements RecordsPort {
  private readonly stateBuf: number;
  private readonly actionBuf: number;
  /** Actions the screens posted, for logs and tests. */
  posted = 0;

  constructor(private readonly m: RecordsModuleExports) {
    checkRecordsSizes(m);
    this.stateBuf = m._web_malloc(RECORDS_STATE_SIZE);
    this.actionBuf = m._web_malloc(RECORDS_ACTION_SIZE);
  }

  publish(state: RecordsState): void {
    encodeRecordsState(state, this.m.HEAPU8, this.stateBuf);
    this.m._web_records_publish(this.stateBuf);
  }

  takeActions(): RecordsAction[] {
    const out: RecordsAction[] = [];
    while (this.m._web_records_take_action(this.actionBuf) === 1) {
      out.push(decodeRecordsAction(this.m.HEAPU8, this.actionBuf));
      this.posted++;
    }
    return out;
  }

  /** Where the records screens' online view is (records_link.h records_online_where). */
  where(): number {
    return this.m._web_records_where();
  }
}
