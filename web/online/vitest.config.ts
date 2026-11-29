import { defineConfig } from 'vitest/config';

export default defineConfig({
  test: {
    include: ['test/**/*.test.ts'],
    environment: 'node',
    testTimeout: 30_000,
    // The lobby picks the in-memory store and STUN-only TURN when these are unset; never let a developer's
    // shell point the tests at a real Upstash database or Cloudflare key.
    env: {
      UPSTASH_REDIS_REST_URL: '',
      UPSTASH_REDIS_REST_TOKEN: '',
      KV_REST_API_URL: '',
      KV_REST_API_TOKEN: '',
      CLOUDFLARE_TURN_KEY_ID: '',
      CLOUDFLARE_TURN_KEY_API_TOKEN: '',
    },
  },
});
