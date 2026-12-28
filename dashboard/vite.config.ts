/// <reference types="vitest/config" />
import react from '@vitejs/plugin-react'
import { defineConfig } from 'vite'

// The local relay (`wrangler dev`, started by `npm run live`). The page asks
// for /live and /reports/ on its own address, as it will when deployed, and
// the dev server passes those on.
const relay = process.env.LOCAL_RELAY_URL ?? 'http://127.0.0.1:8787'

// Only a live build goes in dist/, the folder Cloudflare serves (wrangler.jsonc),
// so a sample build can't be deployed by mistake.
const live = process.env.VITE_FEED === 'live'

// https://vite.dev/config/
export default defineConfig({
  plugins: [react()],
  build: { outDir: live ? 'dist' : 'dist-sample' },
  server: {
    proxy: {
      '^/live$': { target: relay, ws: true },
      '/reports/': { target: relay },
    },
  },
  test: {
    include: ['src/**/*.test.{ts,tsx}', 'scripts/**/*.test.ts', 'worker/**/*.test.ts'],
    environment: 'node', // component tests opt in with `// @vitest-environment jsdom`
  },
})
