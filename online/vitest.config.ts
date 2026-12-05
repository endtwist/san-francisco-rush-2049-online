import { defineConfig } from 'vitest/config';

export default defineConfig({
  test: {
    include: ['test/**/*.test.ts'],
    exclude: ['test/native/**', 'node_modules/**'], // the native end to end: npm run test:native
    environment: 'node',
    testTimeout: 60_000,
    // The functions pick the in-memory store when these are unset; make sure a developer's shell
    // never points the tests at a real Upstash database or Cloudflare key.
    env: {
      UPSTASH_REDIS_REST_URL: '',
      UPSTASH_REDIS_REST_TOKEN: '',
      KV_REST_API_URL: '',
      KV_REST_API_TOKEN: '',
      CLOUDFLARE_TURN_KEY_ID: '',
      CLOUDFLARE_TURN_KEY_API_TOKEN: '',
      // online play is public in every test; the invite gate's tests turn it on (ONLINE_INVITES=on)
      ONLINE_INVITES: '',
      VERCEL: '',
    },
  },
});
