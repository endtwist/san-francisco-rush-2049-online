/**
 * The random racer names (lib/names/racer-names.ts): every name the generator can give is a valid player name for the lobby
 * (cleanName) and passes the game's own name filter, the draws are deterministic for a seed, and the lists stay curated.
 */
import { describe, expect, it } from 'vitest';
import { PLAYER_NAME_MAX, cleanName, isBlocked } from '../lib/server/names.js';
import {
  RACER_ADJECTIVES,
  RACER_ANIMALS,
  RACER_NAME_MAX,
  randomRacerName,
  seededRandom,
} from '../lib/names/racer-names.js';

/** The game's disallowed words (game/frontend/FilterBadChars.c: bad_word_text, game data at 0x80120678), matched as substrings. */
const GAME_BAD_WORDS = [
  'ASSHOLE',
  'ASSWHOLE',
  'FUCK',
  'PHUK',
  'PHUCK',
  'FUK',
  'SHIT',
  'CUM',
  'PISS',
  'CUNT',
  'PUSSY',
  'TWAT',
  'COCK',
  'NIGGER',
  'NIGGA',
  'FAGGOT',
  'FAG',
  'CHINK',
  'GOOK',
  'BEANER',
  'WETBACK',
];

const everyPair = RACER_ADJECTIVES.flatMap((a) => RACER_ANIMALS.map((b) => ({ a, b, name: a + b })));
const fittingPairs = everyPair.filter((p) => p.name.length <= RACER_NAME_MAX);
const WORD = /^[A-Z][a-z]+$/;
const NAME = /^([A-Z][a-z]+)([A-Z][a-z]+)$/;

describe('racer name lists', () => {
  it('have 60-100 capitalised words each, no repeats, no word in both lists', () => {
    for (const list of [RACER_ADJECTIVES, RACER_ANIMALS]) {
      expect(list.length).toBeGreaterThanOrEqual(60);
      expect(list.length).toBeLessThanOrEqual(100);
      for (const w of list) expect(w, w).toMatch(WORD);
      expect(new Set(list).size).toBe(list.length);
    }
    const animals = new Set(RACER_ANIMALS);
    expect(RACER_ADJECTIVES.filter((a) => animals.has(a))).toEqual([]);
  });

  it('match the lobby: the same longest name', () => {
    expect(RACER_NAME_MAX).toBe(PLAYER_NAME_MAX);
  });

  it('fit together mostly: at least 85% of the pairs, and every adjective has animals that fit', () => {
    expect(fittingPairs.length / everyPair.length).toBeGreaterThanOrEqual(0.85);
    for (const a of RACER_ADJECTIVES)
      expect(
        fittingPairs.some((p) => p.a === a),
        a,
      ).toBe(true);
  });

  it('give only names the lobby takes as they are (upper-cased) and the game does not filter', () => {
    for (const { name } of fittingPairs) {
      const upper = name.toUpperCase();
      expect(cleanName(name, PLAYER_NAME_MAX)).toBe(upper);
      expect(isBlocked(upper), name).toBe(false);
      expect(
        GAME_BAD_WORDS.filter((w) => upper.includes(w)),
        name,
      ).toEqual([]);
    }
  });
});

describe('randomRacerName', () => {
  it('is an adjective + an animal, CamelCase, within the limit, never empty', () => {
    const random = seededRandom(1);
    for (let i = 0; i < 5000; i++) {
      const name = randomRacerName(random);
      expect(name.length).toBeGreaterThan(0);
      expect(name.length).toBeLessThanOrEqual(RACER_NAME_MAX);
      const m = NAME.exec(name);
      expect(m, name).not.toBeNull();
      expect(RACER_ADJECTIVES).toContain(m![1]);
      expect(RACER_ANIMALS).toContain(m![2]);
      expect(m![1]).not.toBe(m![2]);
    }
  });

  it('is deterministic for a seed, and different seeds give different names', () => {
    const run = (seed: number) =>
      Array.from(
        { length: 20 },
        (
          (r) => () =>
            randomRacerName(r)
        )(seededRandom(seed)),
      );
    expect(run(42)).toEqual(run(42));
    expect(run(42)).not.toEqual(run(43));
  });

  it('draws again rather than cutting a long pair', () => {
    // the first draw is the longest adjective with the longest animal (too long together); the next draws fit
    const longestAdjective = [...RACER_ADJECTIVES].sort((x, y) => y.length - x.length)[0];
    const longestAnimal = [...RACER_ANIMALS].sort((x, y) => y.length - x.length)[0];
    expect((longestAdjective + longestAnimal).length).toBeGreaterThan(RACER_NAME_MAX);
    const values = [
      (RACER_ADJECTIVES.indexOf(longestAdjective) + 0.5) / RACER_ADJECTIVES.length,
      (RACER_ANIMALS.indexOf(longestAnimal) + 0.5) / RACER_ANIMALS.length,
    ];
    const random = () => values.shift() ?? 0;
    expect(randomRacerName(random)).toBe(RACER_ADJECTIVES[0] + RACER_ANIMALS[0]);
  });

  it('still gives whole words under a tight limit (the fallback), and refuses an impossible one', () => {
    const random = seededRandom(7);
    for (let i = 0; i < 200; i++) {
      const name = randomRacerName(random, 6);
      expect(name.length).toBeLessThanOrEqual(6);
      expect(name).toMatch(NAME);
    }
    expect(() => randomRacerName(random, 3)).toThrow(RangeError);
  });

  it('spreads out: 1000 draws give many different names', () => {
    const random = seededRandom(2049);
    const names = new Set(Array.from({ length: 1000 }, () => randomRacerName(random)));
    expect(names.size).toBeGreaterThan(900);
  });
});
