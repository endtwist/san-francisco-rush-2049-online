/**
 * Seed a local lobby with bot players, for testing the in-game ONLINE screens against real lobby data
 * (the native development bridge: tools/playable/run --online-lobby, or the Mac app's RUSH_ONLINE_LOBBY).
 *
 *   npm run dev &                                  # the lobby on http://127.0.0.1:8787
 *   npx tsx dev/seed-lobby.ts --url http://127.0.0.1:8787 --seconds 120
 *
 * It creates a handful of public rooms (race, circuit, battle, stunt) whose bots keep their presence alive, and one
 * bot room host that starts the race as soon as every other player in its room is ready, the way a person hosting
 * would. Two more bots join any other public room that someone opens (the player's own room, so the host controls
 * have someone to kick or hand over to) and ready up. Each bot uses its own X-Forwarded-For address, so the per-IP session limit does not apply to it.
 * Prints one line per room ("ROOM <id> <code> <name> players=<n>") and one per started match.
 */
import { setTimeout as delay } from 'node:timers/promises';
import { PROTOCOL_HEADER, PROTOCOL_VERSION } from '../lib/protocol/types.js';

interface Args {
  url: string;
  seconds: number;
}

function parseArgs(argv: string[]): Args {
  const args: Args = { url: 'http://127.0.0.1:8787', seconds: 120 };
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === '--url') args.url = argv[++i];
    else if (argv[i] === '--seconds') args.seconds = Number(argv[++i]);
  }
  return args;
}

class Bot {
  token = '';
  playerId = '';
  constructor(
    readonly name: string,
    private readonly base: string,
    private readonly ip: string,
  ) {}

  async call<T = Record<string, unknown>>(method: string, path: string, body?: unknown): Promise<T> {
    const headers: Record<string, string> = { 'x-forwarded-for': this.ip, [PROTOCOL_HEADER]: String(PROTOCOL_VERSION) };
    if (this.token) headers.authorization = `Bearer ${this.token}`;
    if (body !== undefined) headers['content-type'] = 'application/json';
    const res = await fetch(this.base + path, {
      method,
      headers,
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    const json = (await res.json()) as T & { error?: string };
    if (!res.ok) throw new Error(`${this.name} ${method} ${path}: ${res.status} ${json.error ?? ''}`);
    return json;
  }

  async login(): Promise<void> {
    const s = await this.call<{ token: string; playerId: string }>('POST', '/api/session', {
      name: this.name,
      buildHash: '20490001', // the native development build's hash (Rush2049-Mac/Sources/GameCoreBridge/online_lobby_client.c),
    });
    this.token = s.token;
    this.playerId = s.playerId;
  }
}

interface RoomPlan {
  name: string;
  settings: Record<string, unknown>;
  region: string;
  bots: string[];
  ready: boolean[];
  autoStart: boolean;
}

const PLANS: RoomPlan[] = [
  {
    name: 'SKYLINE CLUB',
    settings: { mode: 'race', track: 2, laps: 3, maxSeats: 16, aiFill: true },
    region: 'us-east',
    bots: ['SKYLINE', 'TURBO TINA', 'NITRO NED', 'ZIPPY'],
    ready: [false, true, true, true],
    autoStart: true,
  },
  {
    name: 'NIGHT RUN',
    settings: { mode: 'race', track: 4, laps: 5, maxSeats: 8, aiFill: false },
    region: 'us-west',
    bots: ['APEX', 'VORTEX', 'BLAZE'],
    ready: [false, true, false],
    autoStart: false,
  },
  {
    name: 'DRIFT KINGS',
    settings: { mode: 'circuit', track: 1, maxSeats: 12, aiFill: true, aiLevel: 2 },
    region: 'europe',
    bots: ['ROSA', 'DUSTY'],
    ready: [false, true],
    autoStart: false,
  },
  {
    name: 'BATTLE BOX',
    settings: { mode: 'battle', track: 3, maxSeats: 6, teams: true, points: 10, minutes: 5 },
    region: 'us-east',
    bots: ['MAVERICK', 'PIXEL', 'JETSTREAM'],
    ready: [false, true, true],
    autoStart: false,
  },
  {
    name: 'STUNT JAM',
    settings: { mode: 'stunt', track: 1, maxSeats: 4, minutes: 3 },
    region: 'asia',
    bots: ['COMET', 'GRIDLOCK'],
    ready: [false, false],
    autoStart: false,
  },
];

async function main() {
  const args = parseArgs(process.argv.slice(2));
  let ip = 10;
  const rooms: { plan: RoomPlan; id: string; bots: Bot[] }[] = [];
  for (const plan of PLANS) {
    const bots = plan.bots.map((n) => new Bot(n, args.url, `10.20.0.${ip++}`));
    for (const b of bots) await b.login();
    const created = await bots[0].call<{ room: { id: string; code: string } }>('POST', '/api/rooms', {
      name: plan.name,
      visibility: 'public',
      region: plan.region,
      settings: plan.settings,
    });
    const id = created.room.id;
    for (const [i, b] of bots.entries()) {
      if (i > 0) await b.call('POST', `/api/rooms/${id}/join`, {});
      await b.call('POST', `/api/rooms/${id}/ready`, {
        ready: plan.ready[i],
        car: (i * 5 + 3) % 13,
        colour: i % 8,
      });
    }
    rooms.push({ plan, id, bots });
    console.log(`ROOM ${id} ${created.room.code} ${plan.name} players=${bots.length}`);
  }
  const followers = ['RUSHER', 'NEON'].map((n) => new Bot(n, args.url, `10.20.0.${ip++}`));
  for (const b of followers) await b.login();
  const seeded = new Set(rooms.map((r) => r.id));
  let followed: string | null = null;
  const started = new Set<string>();
  const end = Date.now() + args.seconds * 1000;
  let beat = 0;
  while (Date.now() < end) {
    for (const r of rooms) {
      const host = r.bots[0];
      const { room } = await host.call<{
        room: {
          phase: string;
          hostId: string;
          members: { playerId: string; ready: boolean }[];
          match: { matchId: string } | null;
        };
      }>('GET', `/api/rooms/${r.id}`);
      if (beat % 10 === 0)
        for (const b of r.bots.slice(1)) await b.call('GET', `/api/rooms/${r.id}`).catch(() => undefined);
      const others = room.members.filter((m) => m.playerId !== room.hostId);
      const hostIsBot = room.hostId === host.playerId;
      if (
        r.plan.autoStart &&
        hostIsBot &&
        room.phase === 'lobby' &&
        others.length > r.bots.length - 1 &&
        others.every((m) => m.ready)
      ) {
        const res = await host.call<{ room: { match: { matchId: string; seatCount: number } } }>(
          'POST',
          `/api/rooms/${r.id}/start`,
        );
        started.add(res.room.match.matchId);
        console.log(`MATCH ${r.id} ${res.room.match.matchId} seats=${res.room.match.seatCount}`);
      }
    }
    if (beat % 4 === 0) {
      const { rooms: listed } = await followers[0].call<{ rooms: { id: string; name: string }[] }>(
        'GET',
        '/api/rooms',
      );
      const other = listed.find((r) => !seeded.has(r.id) && r.id !== followed);
      if (other) {
        followed = other.id;
        for (const [i, b] of followers.entries()) {
          await b.call('POST', `/api/rooms/${other.id}/join`, {});
          await b.call('POST', `/api/rooms/${other.id}/ready`, { ready: true, car: 4 + i, colour: 2 + i });
        }
        console.log(`FOLLOW ${other.id} ${other.name}`);
      }
      if (followed)
        for (const b of followers) await b.call('GET', `/api/rooms/${followed}`).catch(() => undefined);
    }
    beat++;
    await delay(500);
  }
  console.log(`DONE rooms=${rooms.length} matches=${started.size}`);
}

main().catch((e) => {
  console.error(e);
  process.exit(1);
});
