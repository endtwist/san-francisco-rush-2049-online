/**
 * One peer's native game for the protocol tests: tools/rollback/net_game (the game in fiber mode, its whole simulation state in machine
 * snapshots, driven through the bridge's gcb_match calls) behind two FIFOs, with synchronous calls, so it plugs into MatchSim like the
 * FakeGame does. Build it with tools/rollback/build.sh.
 */
import { execFileSync, spawn, type ChildProcess } from 'node:child_process';
import { closeSync, openSync, readSync, writeSync } from 'node:fs';
import { join } from 'node:path';
import type { TickInputs } from '../../lib/protocol/index.js';
import type { SimGame } from '../sim/match-sim.js';

export interface NativeStats {
  ticks: number;
  resimulated: number;
  restores: number;
  tickMs: number;
  resimTickMs: number;
  restoreMs: number;
}

export interface NativePlace {
  seat: number;
  kind: number;
  timeMs: number;
  score: number;
}

export class NativeGame implements SimGame {
  tick = -1;
  readonly startField: number;
  /** Every hash this peer reported (tick -> hash), for the cross-peer and reference checks. */
  readonly reported = new Map<number, bigint>();
  private proc: ChildProcess;
  private wfd: number;
  private rfd: number;
  private pending = '';

  constructor(bin: string, resources: string, dir: string, name: string, args: string[]) {
    const inPath = join(dir, `${name}.in`);
    const outPath = join(dir, `${name}.out`);
    execFileSync('mkfifo', [inPath, outPath]);
    const log = openSync(join(dir, `${name}.log`), 'w');
    this.proc = spawn(bin, [resources, inPath, outPath, ...args], { stdio: ['ignore', 'ignore', log] });
    closeSync(log);
    this.wfd = openSync(inPath, 'w'); // blocks until the game opens its end (after its match start)
    this.rfd = openSync(outPath, 'r');
    const ready = this.line();
    const m = /^ready start_field=(\d+)/.exec(ready);
    if (!m) throw new Error(`${name}: ${ready}`);
    this.startField = Number(m[1]);
  }

  private line(): string {
    const buf = Buffer.alloc(4096);
    for (;;) {
      const nl = this.pending.indexOf('\n');
      if (nl >= 0) {
        const l = this.pending.slice(0, nl);
        this.pending = this.pending.slice(nl + 1);
        return l;
      }
      const n = readSync(this.rfd, buf, 0, buf.length, null);
      if (n === 0) throw new Error('net_game closed its output');
      this.pending += buf.subarray(0, n).toString('utf8');
    }
  }

  private call(cmd: string): string {
    writeSync(this.wfd, cmd + '\n');
    const r = this.line();
    if (r.startsWith('error')) throw new Error(`net_game: ${cmd.split(' ')[0]}: ${r}`);
    return r;
  }

  step(ti: TickInputs): void {
    const ev = ti.events.flatMap((e) => [e.type, e.seat]);
    this.call(
      `step ${ti.tick} ${ti.canonical ? 1 : 0} ${ti.inputs.length} ${ti.inputs.join(' ')} ${ti.events.length} ${ev.join(' ')}`,
    );
    this.tick = ti.tick;
  }

  restore(t: number): void {
    this.call(`restore ${t}`);
    this.tick = t - 1;
  }

  reset(): void {
    this.call('reset');
    this.tick = -1;
  }

  hashAfter(t: number): bigint {
    const r = this.call(`hash ${t}`);
    const h = BigInt('0x' + r.split(' ')[2]);
    this.reported.set(t, h);
    return h;
  }

  /** The last frame this peer drew, as the renderer reads its memory (8 MB; tools/render rdl_dump --task 0, rhle_render). */
  frame(path: string): void {
    const r = this.call(`frame ${path}`);
    if (r !== 'ok') throw new Error(`frame: ${r}`);
  }

  /** A bot player's pad for the seat, read from this peer's own (possibly predicted) state. */
  pilot(seat: number): number {
    return Number(this.call(`pilot ${seat}`).split(' ')[1]);
  }

  /** "results N over=0|1 races=R SEAT:KIND:TIME_MS:SCORE ..." (races: a circuit's races) */
  results(): { over: boolean; circuitRaces: number; places: NativePlace[] } {
    const parts = this.call('results').split(' ');
    const places = parts.slice(4).map((p) => {
      const [seat, kind, timeMs, score] = p.split(':').map(Number);
      return { seat, kind, timeMs, score };
    });
    return { over: parts[2] === 'over=1', circuitRaces: Number(parts[3].split('=')[1]), places };
  }

  stats(): NativeStats {
    const kv = Object.fromEntries(
      this.call('stats')
        .split(' ')
        .slice(1)
        .map((p) => p.split('=')),
    );
    return {
      ticks: Number(kv.ticks),
      resimulated: Number(kv.resimulated),
      restores: Number(kv.restores),
      tickMs: Number(kv.tick_ms),
      resimTickMs: Number(kv.resim_tick_ms),
      restoreMs: Number(kv.restore_ms),
    };
  }

  /** Ends the process; a second call does nothing (a match closes its games, the suite's afterAll closes every game it made). */
  close(): void {
    if (this.closed) return;
    this.closed = true;
    try {
      this.call('quit');
    } catch {
      // already gone
    }
    closeSync(this.wfd);
    closeSync(this.rfd);
    this.proc.kill();
  }

  private closed = false;
}
