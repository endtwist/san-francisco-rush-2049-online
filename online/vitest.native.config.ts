import { defineConfig } from 'vitest/config';

// The native end to end (test/native): two native game processes (tools/rollback/net_game) race one lobby match through NetSession.
// Not part of `npm test`: it needs the native build (tools/rollback/build.sh) and runs for minutes.
export default defineConfig({
  test: {
    include: ['test/native/**/*.test.ts'],
    environment: 'node',
    testTimeout: 1_200_000,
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
