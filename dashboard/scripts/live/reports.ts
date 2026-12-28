// Sample report files dated now, a stand-in for the R reports (milestone 7),
// uploaded to the relay's R2 bucket. The portfolio runs through the last
// hourly settlement, as if rebuilt a few minutes after it; calibration is
// dated just after the last New York midnight.
//
//   npm run live:reports       to the local relay (npm run live does this every hour)
//   npm run preview:reports    to the private preview's bucket on Cloudflare
//   --persist-to <dir>         a local relay keeping its state somewhere else (the browser tests)
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import { Calibration, nyDate, nyHour, Portfolio } from "../../src/data/schema.ts";
import { book, calibration, HOUR, iso, MIN, portfolio, REPORT_LAG } from "../fixtures.ts";

const BUCKET = "where-btc-reports"; // wrangler.jsonc
const ROOT = fileURLToPath(new URL("../../", import.meta.url));

export function sampleReports(now: number) {
  const settled = Math.floor((now - REPORT_LAG) / HOUR) * HOUR;
  const today = nyDate(iso(settled));
  const hours = nyHour(iso(settled)) + 1; // settlements from 12 AM through this one
  const live = book(3, 38, 0.02, 0, hours, today);
  const paper = book(5, 56, 0.014, 0, hours, today);
  const dayStart = settled - nyHour(iso(settled)) * HOUR;
  return {
    "portfolio.json": Portfolio.parse(portfolio(live, paper, settled)),
    "calibration.json": Calibration.parse(calibration(dayStart + 12 * MIN)),
  };
}

// Where to upload: the local relay's storage (optionally in another folder), or Cloudflare.
export type Target = { remote: true } | { remote: false; persistTo?: string };

function put(name: string, body: string, target: Target): Promise<void> {
  const where = target.remote ? ["--remote"] : ["--local", ...(target.persistTo ? ["--persist-to", target.persistTo] : [])];
  return new Promise((resolve, reject) => {
    const child = spawn(
      `${ROOT}node_modules/.bin/wrangler`,
      ["r2", "object", "put", `${BUCKET}/${name}`, "--pipe", ...where, "--content-type", "application/json"],
      { cwd: ROOT, stdio: ["pipe", "ignore", "pipe"], env: { ...process.env, WRANGLER_SEND_METRICS: "false", WRANGLER_HIDE_BANNER: "true" } },
    );
    let err = "";
    child.stderr.on("data", (d) => (err += d));
    child.on("error", reject);
    child.on("exit", (code) => (code === 0 ? resolve() : reject(new Error(`uploading ${name} failed:\n${err}`))));
    child.stdin.end(body);
  });
}

export async function uploadReports(now = Date.now(), target: Target = { remote: false }): Promise<string> {
  const files = sampleReports(now);
  for (const [name, data] of Object.entries(files)) await put(name, JSON.stringify(data), target);
  return files["portfolio.json"].settledThrough;
}

if (import.meta.main) {
  const { values } = parseArgs({ options: { remote: { type: "boolean", default: false }, "persist-to": { type: "string" } } });
  const target: Target = values.remote ? { remote: true } : { remote: false, persistTo: values["persist-to"] };
  const through = await uploadReports(Date.now(), target);
  console.log(`Uploaded sample reports to ${values.remote ? "the preview on Cloudflare" : "the local relay"} (portfolio through ${through}).`);
}
