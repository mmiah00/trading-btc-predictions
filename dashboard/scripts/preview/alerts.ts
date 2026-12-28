// npm run preview:alerts: connects the relay's watch to the alert service.
//   1. On healthchecks.io, add a check named "where-btc preview" with a period
//      of 5 minutes and a grace time of 10 minutes.
//   2. Copy its ping URL into .preview.env as WATCH_PING_URL.
//   3. Run this. It sets the Worker's WATCH_PING_URL secret on Cloudflare.
// Within a few minutes the check turns green. From then on the relay checks in
// every 5 minutes, and reports a problem when visitors would have seen one for 3
// minutes (worker/watch.ts). If the check-ins stop, healthchecks.io alerts on its
// own. Never printed.
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const ROOT = fileURLToPath(new URL("../../", import.meta.url));
const url = process.env.WATCH_PING_URL ?? "";
if (!/^https:\/\/[^\s/]+\/\S+$/.test(url) || url.includes("<")) {
  console.error("Set WATCH_PING_URL in .preview.env to the check's ping URL first (https://hc-ping.com/...).");
  process.exit(1);
}

await new Promise<void>((resolve, reject) => {
  const child = spawn(`${ROOT}node_modules/.bin/wrangler`, ["secret", "put", "WATCH_PING_URL"], {
    cwd: ROOT,
    stdio: ["pipe", "inherit", "inherit"],
    env: { ...process.env, WRANGLER_SEND_METRICS: "false", WRANGLER_HIDE_BANNER: "true" },
  });
  child.on("error", reject);
  child.on("exit", (code) => (code === 0 ? resolve() : reject(new Error("wrangler couldn't set the secret (is `npx wrangler login` done?)"))));
  child.stdin.end(url);
});
console.log("Set WATCH_PING_URL on Cloudflare (not shown). The check should turn green within a few minutes.");
