// Browser tests: `npm run e2e`. They build both sites, start them, and run
// e2e/*.spec.ts in Chromium. See e2e/servers.ts.
import { randomBytes } from "node:crypto";
import { defineConfig, devices } from "@playwright/test";
import { LIVE_STATE, LIVE_URL, SAMPLE_URL } from "./e2e/servers.ts";

// A fresh publish token for each run, shared by the test relay and the tests.
// Set once here; the test processes inherit it.
process.env.E2E_PUBLISH_TOKEN ||= randomBytes(32).toString("hex");
const port = (url: string) => new URL(url).port;

export default defineConfig({
  testDir: "e2e",
  fullyParallel: true,
  workers: process.env.CI ? 2 : 4,
  retries: process.env.CI ? 1 : 0,
  reporter: process.env.CI ? [["github"], ["html", { open: "never" }]] : "list",
  use: {
    ...devices["Desktop Chrome"],
    trace: "retain-on-failure",
    // Software WebGL, the same on every machine, for the liquid-metal background.
    launchOptions: { args: ["--use-angle=swiftshader", "--enable-unsafe-swiftshader"] },
  },
  projects: [
    { name: "sample", testMatch: "sample.spec.ts", use: { baseURL: SAMPLE_URL } },
    { name: "live", testMatch: "live.spec.ts", use: { baseURL: LIVE_URL } },
  ],
  webServer: [
    {
      command: `vite build --logLevel warn && vite preview --host 127.0.0.1 --port ${port(SAMPLE_URL)} --strictPort`,
      url: SAMPLE_URL,
      timeout: 120_000,
    },
    {
      command:
        `VITE_FEED=live vite build --logLevel warn && wrangler dev --ip 127.0.0.1 --port ${port(LIVE_URL)} ` +
        `--persist-to ${LIVE_STATE} --show-interactive-dev-session=false --log-level warn ` +
        `--var PUBLISH_TOKEN:${process.env.E2E_PUBLISH_TOKEN} --var KALSHI_FIELDS:show`,
      url: `${LIVE_URL}/`,
      env: { WRANGLER_SEND_METRICS: "false", WRANGLER_HIDE_BANNER: "true" },
      timeout: 120_000,
    },
  ],
});
