/**
 * Random racer names: an adjective and an animal in CamelCase (SwiftOtter, NeonYak), the default name of a new player.
 *
 * The names follow the lobby's player name rules (online/lib/server/names.ts): at most PLAYER_NAME_MAX characters, letters only,
 * so they pass cleanName (which upper-cases them: the game's font has no lower case) and the game's own name filter. A pair longer
 * than the limit is drawn again, never cut. Both lists are short, generic, family-friendly words with no brand names; no word is in
 * both lists, so a name never repeats a word.
 *
 * Shared by the lobby and the browser page (no server imports here).
 */

/** The lobby's longest player name (online/lib/server/names.ts PLAYER_NAME_MAX; game/boot/online_link.h: 1-12 characters). */
export const RACER_NAME_MAX = 12;

export const RACER_ADJECTIVES: readonly string[] = [
  'Amber',
  'Atomic',
  'Azure',
  'Bold',
  'Bouncy',
  'Brave',
  'Breezy',
  'Bright',
  'Bronze',
  'Bubbly',
  'Calm',
  'Cheery',
  'Lively',
  'Clever',
  'Cobalt',
  'Comet',
  'Cool',
  'Copper',
  'Coral',
  'Cosmic',
  'Crimson',
  'Daring',
  'Dashing',
  'Dizzy',
  'Dusty',
  'Eager',
  'Electric',
  'Epic',
  'Fancy',
  'Fearless',
  'Fiery',
  'Frosty',
  'Fuzzy',
  'Gentle',
  'Giant',
  'Glossy',
  'Golden',
  'Grand',
  'Groovy',
  'Gusty',
  'Happy',
  'Hyper',
  'Icy',
  'Indigo',
  'Ivory',
  'Jade',
  'Jolly',
  'Jumpy',
  'Keen',
  'Laser',
  'Lucky',
  'Lunar',
  'Magic',
  'Mega',
  'Mighty',
  'Misty',
  'Neon',
  'Nifty',
  'Nimble',
  'Noble',
  'Orange',
  'Peppy',
  'Pixel',
  'Plucky',
  'Polar',
  'Proud',
  'Purple',
  'Quick',
  'Quiet',
  'Rapid',
  'Retro',
  'Rocket',
  'Rowdy',
  'Royal',
  'Ruby',
  'Rusty',
  'Scarlet',
  'Shiny',
  'Silver',
  'Sleek',
  'Snappy',
  'Solar',
  'Spry',
  'Sparky',
  'Speedy',
  'Steady',
  'Stormy',
  'Sunny',
  'Super',
  'Swift',
  'Thunder',
  'Tiny',
  'Turbo',
  'Ultra',
  'Velvet',
  'Windy',
  'Witty',
  'Zany',
  'Zesty',
  'Zippy',
];

export const RACER_ANIMALS: readonly string[] = [
  'Alpaca',
  'Ant',
  'Badger',
  'Bat',
  'Bear',
  'Bee',
  'Beetle',
  'Bison',
  'Boar',
  'Camel',
  'Cat',
  'Crab',
  'Crane',
  'Cricket',
  'Crow',
  'Deer',
  'Dingo',
  'Dog',
  'Donkey',
  'Duck',
  'Eagle',
  'Eel',
  'Elk',
  'Emu',
  'Falcon',
  'Ferret',
  'Finch',
  'Fox',
  'Frog',
  'Gecko',
  'Gibbon',
  'Goat',
  'Goose',
  'Gopher',
  'Hare',
  'Hawk',
  'Heron',
  'Hippo',
  'Hornet',
  'Hyena',
  'Ibis',
  'Iguana',
  'Jackal',
  'Kiwi',
  'Koala',
  'Lemur',
  'Lion',
  'Lizard',
  'Llama',
  'Lobster',
  'Marlin',
  'Mole',
  'Monkey',
  'Moose',
  'Moth',
  'Mouse',
  'Mule',
  'Newt',
  'Pigeon',
  'Orca',
  'Otter',
  'Owl',
  'Ox',
  'Panda',
  'Parrot',
  'Pelican',
  'Penguin',
  'Pony',
  'Puffin',
  'Quail',
  'Quokka',
  'Rabbit',
  'Raven',
  'Rhino',
  'Robin',
  'Salmon',
  'Seal',
  'Shark',
  'Sloth',
  'Snail',
  'Squid',
  'Swan',
  'Tapir',
  'Tiger',
  'Toad',
  'Toucan',
  'Trout',
  'Tuna',
  'Turtle',
  'Walrus',
  'Whale',
  'Wolf',
  'Wombat',
  'Yak',
  'Zebra',
];

/** A source of random numbers in [0, 1), like Math.random. */
export type RandomSource = () => number;

/** A seeded RandomSource (mulberry32): the same seed gives the same names, for tests. */
export function seededRandom(seed: number): RandomSource {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function pick(words: readonly string[], random: RandomSource): string {
  return words[Math.min(words.length - 1, Math.floor(random() * words.length))];
}

/** Draws before the fallback: with these lists nearly every pair fits, so the fallback is never reached in practice. */
const MAX_DRAWS = 64;

/** A random adjective + animal name, CamelCase, at most `maxLength` characters (whole words: an over-long pair is drawn again). */
export function randomRacerName(random: RandomSource = Math.random, maxLength = RACER_NAME_MAX): string {
  for (let draw = 0; draw < MAX_DRAWS; draw++) {
    const name = pick(RACER_ADJECTIVES, random) + pick(RACER_ANIMALS, random);
    if (name.length <= maxLength) return name;
  }
  // only for a tiny maxLength or a source stuck on long words: draw from the pairs that fit
  const adjective = pick(
    RACER_ADJECTIVES.filter((a) => RACER_ANIMALS.some((b) => a.length + b.length <= maxLength)),
    random,
  );
  if (adjective === undefined) throw new RangeError(`no racer name fits in ${maxLength} characters`);
  return (
    adjective +
    pick(
      RACER_ANIMALS.filter((b) => adjective.length + b.length <= maxLength),
      random,
    )
  );
}
