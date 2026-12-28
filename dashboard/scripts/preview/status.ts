// npm run preview:status: the relay's record of what visitors would have seen
// (worker/watch.ts): what is happening now, whether the alert is up, and every
// problem in the last two weeks with its times and, when it is one of the
// expected kinds, why. `npm run preview:status -- --json` prints it as it came.
import { SITE, WITH_TOKEN } from "./site.ts";

type Incident = { kind: string; what: string; start: string; end: string | null; minutes: number; count?: number; explained?: string; cause?: string };
type Status = {
  now: string;
  watchingSince: string;
  relayStarted: string;
  publisherConnected: boolean;
  forecast: string;
  ages: Record<string, number | null>;
  alert: { ok: boolean; problems: string[] };
  lastCheckIn: { at: string; ok: boolean } | null;
  lastTwoWeeks: Record<string, { count: number; minutes: number; unexplainedMinutes: number }>;
  incidents: Incident[];
};

if (!WITH_TOKEN) {
  console.error("Set PUBLISH_TOKEN in .preview.env first (npm run preview:token).");
  process.exit(1);
}
const res = await fetch(`${SITE}/status`, { headers: WITH_TOKEN, redirect: "manual" });
if (res.status !== 200) {
  console.error(`The site answered ${res.status}: ${res.status === 404 ? "deploy the Worker with the watch first (npm run deploy)" : (await res.text()).slice(0, 200)}`);
  process.exit(1);
}
const s = (await res.json()) as Status;
if (process.argv.includes("--json")) {
  console.log(JSON.stringify(s, null, 2));
  process.exit(0);
}

const when = (t: string) => t.replace("T", " ").replace(/:\d\dZ$/, " UTC");
const days = (Date.parse(s.now) - Date.parse(s.watchingSince)) / 86_400_000;
const a = s.ages;
const fmt = (v: number | null | undefined, unit: string) => (v == null ? "none yet" : `${v} ${unit}`);
console.log(`Watching since ${when(s.watchingSince)} (${days.toFixed(1)} days). The relay last started ${when(s.relayStarted)}.`);
console.log(`Now: forecast ${s.forecast}, publisher ${s.publisherConnected ? "connected" : "NOT connected"}.`);
console.log(
  `  Newest: forecast ${fmt(a.forecastSeconds, "s")} old, price ${fmt(a.priceSeconds, "s")}, 24-hour line ${fmt(a.historyMinutes, "min")}, ` +
    `paper record ${fmt(a.portfolioMinutes, "min")}, calibration ${fmt(a.calibrationHours, "h")}.`,
);
console.log(s.alert.ok ? "Alert: none." : `ALERT:\n${s.alert.problems.map((p) => `  ${p}`).join("\n")}`);
console.log(
  s.lastCheckIn
    ? `Last check-in with healthchecks.io: ${when(s.lastCheckIn.at)} (${s.lastCheckIn.ok ? "ok" : "reported a problem"}).`
    : "No check-in with healthchecks.io yet (npm run preview:alerts sets it up).",
);

const kinds = Object.entries(s.lastTwoWeeks);
if (!kinds.length) console.log("\nThe last two weeks: nothing a visitor would have noticed.");
else {
  console.log("\nThe last two weeks:");
  for (const [kind, t] of kinds)
    console.log(`  ${kind.padEnd(12)} ${String(t.count).padStart(4)} time(s), ${t.minutes} min in all, ${t.unexplainedMinutes} min unexplained`);
  console.log("\nNewest first:");
  for (const i of s.incidents) {
    const span = `${when(i.start)} to ${i.end ? when(i.end).slice(11) : "now"}`;
    const extra = [i.count && i.count > 1 ? `${i.count} times` : "", i.explained ? `expected: ${i.explained}` : "", i.cause ? `cause: ${i.cause}` : ""]
      .filter(Boolean)
      .join("; ");
    console.log(`  ${span} (${i.minutes} min) ${i.what}${extra ? `\n      ${extra}` : ""}`);
  }
}
