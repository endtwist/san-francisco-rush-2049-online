/**
 * The C layout of the records screens' contract (game/frontend/records_link.h) against records-layout.ts: every field's offset
 * and size as the C compiler lays them out, and round trips of a state and an action.
 */
import { execFileSync, spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { describe, expect, it } from 'vitest';
import {
  RECORDS_ACTION_DEF,
  RECORDS_ACTION_SIZE,
  RECORDS_STATE_DEF,
  RECORDS_STATE_SIZE,
  RecordsActionKind,
  RecordsBoardStatus,
  RecordsMetric,
  RecordsPostState,
  decodeRecordsAction,
  decodeRecordsState,
  emptyRecordsState,
  encodeRecordsAction,
  encodeRecordsState,
} from '../src/records-layout.js';
import { layoutLines } from '../src/state-layout.js';

const HEADER_DIR = resolve(dirname(fileURLToPath(import.meta.url)), '../../../game/frontend');
const hasCc = spawnSync('cc', ['--version']).status === 0;

function cLayout(lines: string[]): string[] {
  const dir = mkdtempSync(join(tmpdir(), 'records-layout-'));
  try {
    const prints = lines.map((l) => {
      const path = l.split(' ')[0];
      const [type, ...member] = path.split('.');
      const m = member.join('.');
      return `  printf("${path} %zu %zu\\n", offsetof(${type}, ${m}), sizeof(((${type} *)0)->${m}));`;
    });
    const src = [
      '#include <stddef.h>',
      '#include <stdio.h>',
      '#include "records_link.h"',
      'int main(void) {',
      ...prints,
      '  printf("sizeof RecordsState %zu\\nsizeof RecordsAction %zu\\n", sizeof(RecordsState), sizeof(RecordsAction));',
      '  return 0;',
      '}',
    ].join('\n');
    writeFileSync(join(dir, 'layout.c'), src);
    execFileSync('cc', ['-std=c11', '-I', HEADER_DIR, '-o', join(dir, 'layout'), join(dir, 'layout.c')]);
    return execFileSync(join(dir, 'layout'), { encoding: 'utf8' }).trim().split('\n');
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

describe('the C layout of records_link.h', () => {
  it.skipIf(!hasCc)('matches the compiler for every field', () => {
    const ts = [...layoutLines(RECORDS_STATE_DEF), ...layoutLines(RECORDS_ACTION_DEF)];
    const c = cLayout(ts);
    expect(c.slice(0, -2)).toEqual(ts);
    expect(c.slice(-2)).toEqual([
      `sizeof RecordsState ${RECORDS_STATE_SIZE}`,
      `sizeof RecordsAction ${RECORDS_ACTION_SIZE}`,
    ]);
  });

  it('round-trips a state (count follows the entries, names truncated) and an action', () => {
    const s = emptyRecordsState();
    s.player_name = 'RACER';
    s.key = { metric: RecordsMetric.Lap, track: 3, direction: 2 };
    s.status = RecordsBoardStatus.Ready;
    s.total = 42;
    s.entries = Array.from({ length: 12 }, (_, i) => ({
      rank: i + 1,
      name: i === 0 ? 'X'.repeat(40) : `P${i}`,
      value: 60000 + i,
      car: i % 13,
      ghost: i % 2,
      run_id: `run${String(i).padStart(16, '0')}`,
    }));
    s.post = { state: RecordsPostState.Posted, key: s.key, value: 61000, rank: 3, improved: 1, best: 61000, message: 'OK', has_ghost: 1, ghost_name: 'ALPHA', ghost_value: 60500 };
    s.trials = 1;
    const back = decodeRecordsState(encodeRecordsState(s));
    expect(back.count).toBe(10);
    expect(back.entries).toHaveLength(10);
    expect(back.entries[0].name).toBe('X'.repeat(15));
    expect(back.entries[9]).toMatchObject({ rank: 10, name: 'P9', value: 60009, ghost: 1, run_id: 'run0000000000000009' });
    expect(back.post).toMatchObject({ state: RecordsPostState.Posted, rank: 3, improved: 1, key: { metric: 1, track: 3, direction: 2 }, has_ghost: 1, ghost_name: 'ALPHA', ghost_value: 60500 });
    expect(back.trials).toBe(1);
    const a = { kind: RecordsActionKind.RaceGhost, key: s.key, value: 7, run_id: 'run0123456789abcdef', paint: 1 };
    expect(decodeRecordsAction(encodeRecordsAction(a))).toEqual(a);
  });
});
