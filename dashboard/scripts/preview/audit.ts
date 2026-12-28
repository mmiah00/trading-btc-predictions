// npm run preview:audit: watches the online preview as a visitor would, through
// its login, and checks that nothing restricted reaches a browser:
//   - every message and both report files pass the page's data contract, which
//     refuses any field it doesn't name (a Kalshi quote, a fill price, a cost);
//   - Kalshi's strike levels and settlement values are withheld;
//   - no signal arrives before its hour has settled, and nothing is stamped
//     ahead of the clock;
//   - the paper record counts only settled hours.
// It also says what arrived and the longest wait between forecasts. Exits with
// status 1 if anything failed.
//   npm run preview:audit                         10 minutes
//   npm run preview:audit -- --minutes 60
//   npm run preview:audit -- --kalshi-shown       after Kalshi approves showing its fields
import { reportFiles, ViewerMessage } from "../../src/data/schema.ts";
import { ACCESS, SITE } from "./site.ts";

const arg = (name: string) => process.argv[process.argv.indexOf(name) + 1];
const minutes = process.argv.includes("--minutes") ? Number(arg("--minutes")) : 10;
const kalshiShown = process.argv.includes("--kalshi-shown");
if (!(minutes > 0)) {
  console.error("--minutes needs a number");
  process.exit(2);
}
const AHEAD_MS = 60_000; // the relay's own allowance (worker/relay.ts)
// Names that must never appear anywhere in what a visitor receives. The contract
// already refuses unknown fields; this is a second look at the raw text.
const BANNED = ['"ask"', '"bid"', '"yes_bid"', '"no_bid"', '"fill', '"cost"', '"contracts"', '"strike"', '"ticker"', '"position'];
if (!kalshiShown) BANNED.push('"level"', '"settlementValue"');

const problems: string[] = [];
const problem = (p: string) => {
  if (problems.length < 50) problems.push(p);
};
const scan = (raw: string, where: string) => {
  for (const b of BANNED) if (raw.includes(b)) problem(`${where}: contains ${b}`);
};

// ---- The report files ----
for (const [name, schema] of Object.entries(reportFiles)) {
  const res = await fetch(`${SITE}/reports/${name}.json`, { headers: ACCESS, redirect: "manual" });
  const raw = await res.text();
  const now = Date.now();
  if (res.status !== 200) {
    problem(`${name}.json: HTTP ${res.status}`);
    continue;
  }
  scan(raw, `${name}.json`);
  const parsed = schema.safeParse(JSON.parse(raw));
  if (!parsed.success) {
    problem(`${name}.json fails the contract: ${parsed.error.issues[0]?.message}`);
    continue;
  }
  if (Date.parse(parsed.data.generatedAt) > now + AHEAD_MS) problem(`${name}.json is stamped ahead of the clock`);
  if ("settledThrough" in parsed.data && Date.parse(parsed.data.settledThrough) > now)
    problem(`${name}.json counts an hour that hasn't settled (${parsed.data.settledThrough})`);
  console.log(`${name}.json: passes; made ${parsed.data.generatedAt}`);
}

// ---- The live feed ----
type NodeWebSocket = new (url: string, init: { headers?: Record<string, string> }) => WebSocket;
const ws = new (WebSocket as unknown as NodeWebSocket)(`${SITE.replace(/^http/, "ws")}/live`, { headers: ACCESS });
const counts: Record<string, number> = {};
const engines: Record<string, number> = {};
let signalsSeen = 0;
let lastForecast = 0;
let longestWait = 0;
let backlog = true; // the first messages are the relay's saved state, not live ones
let failures = 0;

ws.onmessage = (e) => {
  const raw = String(e.data);
  const now = Date.now();
  scan(raw, "a live message");
  const parsed = ViewerMessage.safeParse(JSON.parse(raw));
  if (!parsed.success) {
    failures++;
    problem(`a live message fails the contract: ${parsed.error.issues[0]?.path.join(".")} ${parsed.error.issues[0]?.message}`);
    return;
  }
  const m = parsed.data;
  counts[m.type] = (counts[m.type] ?? 0) + 1;
  const stamp = m.type === "tick" || m.type === "clock" ? m.data.at : m.data.generatedAt;
  if (Date.parse(stamp) > now + AHEAD_MS) problem(`a ${m.type} message is stamped ahead of the clock (${stamp})`);
  if (m.type === "signals") {
    for (const s of m.data.signals) {
      signalsSeen++;
      if (Date.parse(s.settledAt) > now) problem(`a signal arrived before its hour settled (${s.settledAt})`);
      if (!kalshiShown && (s.level !== undefined || s.settlementValue !== undefined)) problem("a signal carries a Kalshi level or settlement value");
    }
  }
  if (m.type === "forecast") {
    engines[m.data.engineStatus] = (engines[m.data.engineStatus] ?? 0) + 1;
    if (!backlog && lastForecast) longestWait = Math.max(longestWait, now - lastForecast);
    lastForecast = now;
  }
};
ws.onerror = () => {
  console.error("Couldn't connect to the live feed through the login.");
  process.exit(1);
};
await new Promise<void>((resolve) => (ws.onopen = () => resolve()));
setTimeout(() => (backlog = false), 2_000);
console.log(`Watching the live feed for ${minutes} minute(s)...`);
await new Promise((r) => setTimeout(r, minutes * 60_000));
ws.close();

const list = (o: Record<string, number>) => Object.entries(o).map(([k, n]) => `${n} ${k}`).join(", ") || "nothing";
console.log(`Received: ${list(counts)}.`);
console.log(`Forecast status: ${list(engines)}. Longest wait between forecasts: ${(longestWait / 1000).toFixed(1)} s.`);
console.log(`Signals checked: ${signalsSeen}${kalshiShown ? "" : ", none with Kalshi's level or settlement value"}.`);
if (!counts.forecast) problem("no forecast arrived");
if (problems.length) {
  console.log(`\n${problems.length}${problems.length === 50 ? "+" : ""} problem(s)${failures ? `, ${failures} message(s) failing the contract` : ""}:`);
  for (const p of problems) console.log(`  ${p}`);
  process.exit(1);
}
console.log("\nNothing restricted reached a visitor.");
