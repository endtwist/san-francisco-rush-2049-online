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
      // invites are on in every test unless the test turns them off (VERCEL set would make them unconditional)
      ONLINE_INVITES: '',
      VERCEL: '',
    },
  },
});
