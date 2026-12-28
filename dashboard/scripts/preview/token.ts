// npm run preview:token: makes a new publish token for the private preview,
// sets it as the Worker's PUBLISH_TOKEN secret on Cloudflare, then saves it in
// .preview.env (git ignores it). Run it once after the first deploy, and again
// whenever you want a new token; the old one stops working. Never printed.
import { spawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { chmodSync, existsSync, readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

const ROOT = fileURLToPath(new URL("../../", import.meta.url));
const FILE = `${ROOT}.preview.env`;

function setSecret(value: string): Promise<void> {
  return new Promise((resolve, reject) => {
    const child = spawn(`${ROOT}node_modules/.bin/wrangler`, ["secret", "put", "PUBLISH_TOKEN"], {
      cwd: ROOT,
      stdio: ["pipe", "inherit", "inherit"],
      env: { ...process.env, WRANGLER_SEND_METRICS: "false", WRANGLER_HIDE_BANNER: "true" },
    });
    child.on("error", reject);
    child.on("exit", (code) => (code === 0 ? resolve() : reject(new Error("wrangler couldn't set the secret (is `npx wrangler login` done, and the site deployed?)"))));
    child.stdin.end(value);
  });
}

const token = randomBytes(32).toString("hex");
await setSecret(token); // on Cloudflare first, so the saved copy always matches

const before = readFileSync(existsSync(FILE) ? FILE : `${ROOT}.preview.env.example`, "utf8");
const after = /^PUBLISH_TOKEN=.*$/m.test(before)
  ? before.replace(/^PUBLISH_TOKEN=.*$/m, `PUBLISH_TOKEN=${token}`)
  : `${before.replace(/\n?$/, "\n")}PUBLISH_TOKEN=${token}\n`;
writeFileSync(FILE, after, { mode: 0o600 });
chmodSync(FILE, 0o600);
console.log("Set a new PUBLISH_TOKEN on Cloudflare and saved it in .preview.env (not shown).");
