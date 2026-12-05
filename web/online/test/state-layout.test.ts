import { execFileSync, spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { describe, expect, it } from 'vitest';
import { OnlineActionKind, OnlineSeatKind, emptyAction, emptyState } from '../src/online-types.js';
import {
  ACTION_DEF,
  ACTION_SIZE,
  STATE_DEF,
  STATE_SIZE,
  decodeAction,
  decodeState,
  encodeAction,
  encodeState,
  layoutLines,
} from '../src/state-layout.js';

const HEADER_DIR = resolve(dirname(fileURLToPath(import.meta.url)), '../../../game/boot');
const hasCc = spawnSync('cc', ['--version']).status === 0;
if (!hasCc) console.warn('state-layout: no `cc` on PATH, so the C offsets cannot be checked here');

/** Every "path offset size" line, as the C compiler lays out online_link.h. */
function cLayout(lines: string[]): string[] {
  const dir = mkdtempSync(join(tmpdir(), 'online-layout-'));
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
      '#include "online_link.h"',
      'int main(void) {',
      ...prints,
      '  printf("sizeof OnlineState %zu\\nsizeof OnlineAction %zu\\n", sizeof(OnlineState), sizeof(OnlineAction));',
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

describe('the C layout of online_link.h', () => {
  it.skipIf(!hasCc)('matches the compiler for every field', () => {
    const ts = [...layoutLines(STATE_DEF), ...layoutLines(ACTION_DEF)];
    const c = cLayout(ts);
    expect(c.slice(0, -2)).toEqual(ts);
    expect(c.slice(-2)).toEqual([`sizeof OnlineState ${STATE_SIZE}`, `sizeof OnlineAction ${ACTION_SIZE}`]);
  });

  it('round-trips a state and an action', () => {
    const s = emptyState();
    s.serial = 7;
    s.player_name = 'RACER';
    s.status = 'X'.repeat(80); // longer than the C array: truncated, NUL-terminated
    s.rooms = [
      {
        id: 'r1',
        name: 'SKYLINE',
        host_name: 'APEX',
        mode: 2,
        track: 5,
        laps: 3,
        ai_fill: 0,
        region: 1,
        players: 4,
        max_seats: 8,
        phase: 0,
        ping_ms: -1,
      },
    ];
    s.room.in_room = 1;
    s.room.seats[15] = {
      kind: OnlineSeatKind.HUMAN,
      player_id: 'p15',
      name: 'LAST',
      car: 12,
      colour: 3,
      ready: 1,
      is_host: 0,
      is_you: 1,
      team: 2,
    };
    s.match.seed = 0xfedcba98;
    s.results.places[3].time_ms = 123456;
    const back = decodeState(encodeState(s));
    expect(back.status).toBe('X'.repeat(47));
    expect({ ...back, status: s.status, room_count: 0 }).toEqual({ ...s, room_count: 0 });
    expect(back.room_count).toBe(1);

    const a = emptyAction(OnlineActionKind.CREATE);
    a.text = 'FRIDAY NIGHT';
    a.settings.points = 9;
    a.filter_mode = -1;
    a.team = 3;
    const mem = new Uint8Array(ACTION_SIZE + 16);
    encodeAction(a, mem, 16);
    expect(decodeAction(mem, 16)).toEqual(a);
  });
});
