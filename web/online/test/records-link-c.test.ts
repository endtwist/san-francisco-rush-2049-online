/**
 * The records mailbox itself (game/frontend/records_link.c), compiled with the host's C compiler: no host until the first publish,
 * reads only when the serial changed, actions taken oldest first, a full queue dropping the oldest, the pump run before a read,
 * and reset.
 */
import { execFileSync, spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { expect, it } from 'vitest';

const FRONTEND = resolve(dirname(fileURLToPath(import.meta.url)), '../../../game/frontend');
const hasCc = spawnSync('cc', ['--version']).status === 0;

const PROGRAM = String.raw`
#include <stdio.h>
#include <string.h>
#include "records_link.h"
static int pumped;
static void pump(void *user) { (void)user; pumped++; }
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main(void) {
    RecordsState s, out;
    RecordsAction a, got;
    memset(&s, 0, sizeof s);
    memset(&out, 0, sizeof out);
    CHECK(!records_link_has_host());
    CHECK(!records_link_read(&out, 0));                 /* nothing published: nothing to read */
    s.status = RECORDS_BOARD_LOADING;
    records_link_publish(&s);
    CHECK(records_link_has_host());
    CHECK(records_link_read(&out, 0) && out.serial == 1 && out.status == RECORDS_BOARD_LOADING);
    CHECK(!records_link_read(&out, out.serial));          /* unchanged */
    s.status = RECORDS_BOARD_READY; s.count = 3;
    records_link_publish(&s);
    CHECK(records_link_read(&out, 1) && out.serial == 2 && out.count == 3);
    for (int i = 0; i < 20; i++) { memset(&a, 0, sizeof a); a.kind = RECORDS_ACT_SHOW_BOARD; a.value = i; records_link_post(&a); }
    CHECK(records_link_take_action(&got) && got.value == 4);   /* a queue of 16: the four oldest were dropped */
    int n = 1;
    while (records_link_take_action(&got)) n++;
    CHECK(n == 16 && got.value == 19);
    records_link_set_pump(pump, NULL);
    records_link_read(&out, out.serial);
    CHECK(pumped == 1);
    records_link_reset();
    CHECK(!records_link_has_host());
    records_link_read(&out, 0);
    CHECK(pumped == 1);                                   /* the pump went with the reset */
    printf("OK\n");
    return 0;
}`;

it.skipIf(!hasCc)('records_link.c: the mailbox between the records screens and their host', () => {
  const dir = mkdtempSync(join(tmpdir(), 'records-link-'));
  try {
    writeFileSync(join(dir, 'test.c'), PROGRAM);
    execFileSync('cc', ['-std=gnu11', '-I', FRONTEND, '-o', join(dir, 'test'), join(dir, 'test.c'), join(FRONTEND, 'records_link.c'), '-lpthread']);
    expect(execFileSync(join(dir, 'test'), { encoding: 'utf8' }).trim()).toBe('OK');
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
