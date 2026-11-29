import { describe, expect, it } from 'vitest';
import {
  ExportSignatureError,
  MATCH_EXPORT_FUNCTIONS,
  WasmGameTimeline,
  checkedMatchExports,
  type MatchModuleExports,
} from '../src/wasm-game-timeline.js';

/**
 * Real WebAssembly modules, assembled by hand, that export every function of MatchModuleExports with a chosen
 * signature: all i32 (the u32 wrapper exports lane wasm provides), or one export with an i64 parameter or result (a
 * -sMEMORY64=2 export left unwrapped). Each function returns 0.
 */
const I32 = 0x7f;
const I64 = 0x7e;
function u8(...b: number[]): number[] {
  return b;
}
function leb(n: number): number[] {
  const out: number[] = [];
  do {
    let b = n & 0x7f;
    n >>>= 7;
    if (n) b |= 0x80;
    out.push(b);
  } while (n);
  return out;
}
function section(id: number, body: number[]): number[] {
  return [id, ...leb(body.length), ...body];
}
function vec(items: number[][]): number[] {
  return [...leb(items.length), ...items.flat()];
}
function moduleBytes(sig: Record<string, { params: number[]; result: number }>): Uint8Array {
  const names = MATCH_EXPORT_FUNCTIONS as readonly string[];
  const types = names.map((n) => [0x60, ...vec(sig[n].params.map((p) => [p])), 1, sig[n].result]);
  const funcs = names.map((_, i) => leb(i));
  const exports = [
    ...names.map((n, i) => [...leb(n.length), ...new TextEncoder().encode(n), 0x00, ...leb(i)]),
    [...leb(6), ...new TextEncoder().encode('memory'), 0x02, 0],
  ];
  const bodies = names.map((n) => {
    const code = [0x00, sig[n].result === I64 ? 0x42 : 0x41, 0x00, 0x0b];
    return [...leb(code.length), ...code];
  });
  return new Uint8Array([
    ...u8(0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00),
    ...section(1, vec(types)),
    ...section(3, vec(funcs)),
    ...section(5, vec([[0x00, 1]])),
    ...section(7, vec(exports)),
    ...section(10, vec(bodies)),
  ]);
}
const ARITY: Record<string, number> = {
  _malloc: 1,
  _free: 1,
  _gcb_web_match_begin: 7,
  _gcb_web_snapshot_ranges: 2,
  _gcb_match_advance: 1,
  _gcb_match_rollback_to: 1,
  _gcb_match_state_hash: 2,
  _gcb_match_reset_to_start: 0,
  _gcb_match_simulated_tick: 0,
  _gcb_match_over: 0,
};
function instantiate(
  override: Record<string, { params: number[]; result: number }> = {},
): MatchModuleExports {
  const sig: Record<string, { params: number[]; result: number }> = {};
  for (const n of MATCH_EXPORT_FUNCTIONS)
    sig[n] = override[n] ?? { params: Array(ARITY[n]).fill(I32), result: I32 };
  const instance = new WebAssembly.Instance(new WebAssembly.Module(moduleBytes(sig).buffer as ArrayBuffer));
  return instance.exports as unknown as MatchModuleExports;
}

describe('the match exports take and return u32 numbers', () => {
  it('a module whose exports are all i32 passes the check, and every call goes through', () => {
    const exports = checkedMatchExports(instantiate());
    expect(exports._malloc(16)).toBe(0);
    expect(exports._gcb_web_match_begin(0, 2, 3, 2, 0xdeadbeef, 60, 30)).toBe(0);
    expect(exports._gcb_match_rollback_to(5)).toBe(0);
    expect(() => new WasmGameTimeline(instantiate(), () => 0)).not.toThrow();
  });

  it.each([
    ['_malloc', { params: [I64], result: I64 }],
    ['_gcb_match_advance', { params: [I64], result: I32 }],
    ['_gcb_match_rollback_to', { params: [I64], result: I32 }],
    ['_gcb_match_state_hash', { params: [I64, I64], result: I32 }],
    ['_gcb_web_snapshot_ranges', { params: [I64, I32], result: I32 }],
  ])('an unwrapped %s with a BigInt parameter fails loudly, naming it', (name, sig) => {
    const exports = checkedMatchExports(instantiate({ [name]: sig }));
    const fn = exports[name as keyof MatchModuleExports] as unknown as (...a: number[]) => number;
    const call = () => fn(...Array(ARITY[name]).fill(1));
    expect(call).toThrow(ExportSignatureError);
    expect(call).toThrow(new RegExp(`${name} takes a 64-bit`));
  });

  it.each([['_gcb_match_simulated_tick'], ['_gcb_match_over']])(
    'an unwrapped %s returning a BigInt fails loudly, naming it',
    (name) => {
      const exports = checkedMatchExports(instantiate({ [name]: { params: [], result: I64 } }));
      const fn = exports[name as keyof MatchModuleExports] as unknown as () => number;
      expect(fn).toThrow(new RegExp(`${name} returns a 64-bit`));
    },
  );

  it('a missing export or memory is reported by name', () => {
    const exports = { ...instantiate() } as Partial<MatchModuleExports>;
    delete exports._gcb_match_over;
    expect(() => checkedMatchExports(exports as MatchModuleExports)).toThrow(/no _gcb_match_over/);
    expect(() =>
      checkedMatchExports({ ...instantiate(), memory: undefined } as unknown as MatchModuleExports),
    ).toThrow(/no memory/);
  });
});
