// npm run live: the whole live setup on this computer, in one terminal.
//
//   1. the relay (wrangler dev) on 127.0.0.1:8787, keeping its state in .wrangler/
//   2. sample report files in the relay's local R2 bucket, renewed every hour
//   3. the site in live mode on http://127.0.0.1:5173
//   4. the stand-in publisher, streaming made-up messages into the relay
//
//   npm run live -- --engine halted       pretend trading is halted (or: off)
//   npm run live -- --withhold-kalshi     relay without strike levels and settlement values
//
// Ctrl-C stops everything. Nothing leaves this computer.
import { spawn, type ChildProcess } from "node:child_process";
import { randomBytes } from "node:crypto";
import { existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import { devVarsToken, LOCAL_RELAY, publish } from "./publish.ts";
import { uploadReports } from "./reports.ts";
import type { Engine } from "./sim.ts";

const ROOT = fileURLToPath(new URL("../../", import.meta.url));
const DEV_VARS = `${ROOT}.dev.vars`;
const SITE_PORT = 5173;
const bin = (name: string) => `${ROOT}node_modules/.bin/${name}`;

const { values } = parseArgs({
  options: { engine: { type: "string", default: "ok" }, "withhold-kalshi": { type: "boolean", default: false } },
});
const engine = values.engine as Engine;
if (!["ok", "halted", "off"].includes(engine)) throw new Error("--engine must be ok, halted or off");

const say = (line: string) => console.log(`\x1b[2m[live]\x1b[0m ${line}`);

// A local-only token, made once and kept in .dev.vars (git ignores it).
if (!devVarsToken()) {
  const old = existsSync(DEV_VARS) ? readFileSync(DEV_VARS, "utf8") : "";
  const gap = old && !old.endsWith("\n") ? "\n" : "";
  writeFileSync(DEV_VARS, `${old}${gap}PUBLISH_TOKEN=${randomBytes(32).toString("hex")}\n`, { mode: 0o600 });
  say("made a local publish token in .dev.vars (not committed)");
}
const token = devVarsToken()!;

const children: ChildProcess[] = [];
let stopping = false;

function run(name: string, cmd: string, args: string[], env: Record<string, string> = {}) {
  const child = spawn(cmd, args, {
    cwd: ROOT,
    stdio: ["ignore", "pipe", "pipe"],
    env: { ...process.env, WRANGLER_SEND_METRICS: "false", WRANGLER_HIDE_BANNER: "true", ...env },
  });
  const prefix = (chunk: Buffer) =>
    chunk.toString().split("\n").filter((l) => l.trim()).forEach((l) => console.log(`\x1b[2m[${name}]\x1b[0m ${l}`));
  child.stdout!.on("data", prefix);
  child.stderr!.on("data", prefix);
  child.on("exit", (code) => {
    if (!stopping) {
      say(`${name} stopped unexpectedly (exit ${code}); shutting down`);
      void shutdown(1);
    }
  });
  children.push(child);
  return child;
}

let publisher: { stop(): void } | undefined;
let hourly: ReturnType<typeof setTimeout> | undefined;

async function shutdown(code = 0) {
  if (stopping) return;
  stopping = true;
  clearTimeout(hourly);
  publisher?.stop();
  await Promise.all(
    children.map((c) => new Promise<void>((resolve) => {
      if (c.exitCode !== null) return resolve();
      c.once("exit", () => resolve());
      c.kill("SIGTERM");
    })),
  );
  process.exit(code);
}
process.on("SIGINT", () => void shutdown());
process.on("SIGTERM", () => void shutdown());

async function waitFor(url: string, what: string, seconds = 60) {
  for (let i = 0; i < seconds * 4; i++) {
    try {
      await fetch(url);
      return;
    } catch {
      await new Promise((r) => setTimeout(r, 250));
    }
  }
  say(`${what} didn't start within ${seconds} s`);
  await shutdown(1);
}

say("starting the relay…");
mkdirSync(`${ROOT}dist`, { recursive: true }); // the relay also serves the built page from here
const port = new URL(LOCAL_RELAY).port;
run("relay", bin("wrangler"), [
  "dev", "--ip", "127.0.0.1", "--port", port, "--show-interactive-dev-session=false", "--log-level", "warn",
  "--var", `KALSHI_FIELDS:${values["withhold-kalshi"] ? "withhold" : "show"}`,
]);
await waitFor(`${LOCAL_RELAY}/reports/`, "The relay");

const renewReports = async () => {
  try {
    say(`uploaded sample reports (portfolio through ${await uploadReports()})`);
  } catch (e) {
    say(String(e));
  }
  // Again at 4½ minutes past the next hour, a few minutes after its settlement, as R will.
  const hour = 3_600_000, lag = 4.5 * 60_000;
  hourly = setTimeout(renewReports, hour - ((Date.now() - lag) % hour));
};
await renewReports();

publisher = publish({ url: `${LOCAL_RELAY.replace(/^http/, "ws")}/publish`, token, engine, log: (l) => console.log(`\x1b[2m[publisher]\x1b[0m ${l}`) });

run("site", bin("vite"), ["--host", "127.0.0.1", "--port", String(SITE_PORT), "--strictPort", "--logLevel", "warn"], { VITE_FEED: "live" });
await waitFor(`http://127.0.0.1:${SITE_PORT}/`, "The site");
say(`ready: open http://127.0.0.1:${SITE_PORT} (open it in two windows to see both update). Ctrl-C stops everything.`);
