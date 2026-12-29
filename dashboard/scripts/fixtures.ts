// Builds the sample data in public/fixtures: one folder per page state, each
// holding the socket messages a new visitor receives (live.json) and the two
// report files (portfolio.json, rebuilt after every settlement, and
// calibration.json, daily). Every number is made up and
// every file says isSample: true. Levels follow the paper-trading log
// (Bitcoin near $49,900, strikes $100 apart, about $22 of spread per
// square-root minute), so the page is designed against realistic sizes.
//
// Seeded, so the output is identical on every run. Run `npm run fixtures`
// after changing this file; a test fails if the files on disk are out of date.
import type { Book, Calibration, Envelope, Forecast, Portfolio, Price, Signal, Signals, Tick } from "../src/data/schema.ts";
import { QUANTILES } from "../src/data/schema.ts";

export type Scenario = { name: string; label: string; now: string; note: string };

export const MIN = 60_000;
export const HOUR = 60 * MIN;
const NOW = Date.parse("2026-12-27T15:41:30Z"); // 10:41:30 a.m. in New York
const SETTLE = Date.parse("2026-12-27T16:00:00Z");
const DAILY_AT = "2026-12-27T05:12:00Z"; // calibration: runs just after the New York day ends
const SETTLED = Date.parse("2026-12-27T15:00:00Z"); // portfolio: through the 10 AM ET settlement
export const REPORT_LAG = 4 * MIN; // and rebuilt this long after it
const LATE_BY = 3; // hours, for the "record update late" state
export const SPOT = 49_881.37;
export const SIGMA = 0.00044; // per-minute relative spread
const MODEL_VERSION = "6";

export const iso = (t: number) => new Date(t).toISOString().replace(".000Z", "Z");
export const cents = (x: number) => Math.round(x * 100) / 100;
export const base = (generatedAt: number | string) => ({
  schemaVersion: 1 as const,
  generatedAt: typeof generatedAt === "string" ? generatedAt : iso(generatedAt),
  isSample: true,
});

// Park–Miller generator and Box–Muller normals.
export function random(seed: number) {
  let s = seed;
  const u = () => (s = (s * 16807) % 2147483647) / 2147483647;
  for (let i = 0; i < 10; i++) u(); // small seeds give tiny first draws
  const gauss = () => Math.sqrt(-2 * Math.log(u())) * Math.cos(2 * Math.PI * u());
  return { u, gauss };
}

// Standard normal CDF (Abramowitz and Stegun 7.1.26) and its inverse (Acklam).
export function Phi(x: number) {
  const t = 1 / (1 + 0.3275911 * Math.abs(x) / Math.SQRT2);
  const y = 1 - t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429)))) * Math.exp(-x * x / 2);
  return x >= 0 ? (1 + y) / 2 : (1 - y) / 2;
}
function invPhi(p: number) {
  const a = [-39.69683028665376, 220.9460984245205, -275.9285104469687, 138.357751867269, -30.66479806614716, 2.506628277459239];
  const b = [-54.47609879822406, 161.5858368580409, -155.6989798598866, 66.80131188771972, -13.28068155288572];
  const c = [-0.007784894002430293, -0.3223964580411365, -2.400758277161838, -2.549732539343734, 4.374664141464968, 2.938163982698783];
  const d = [0.007784695709041462, 0.3224671290700398, 2.445134137142996, 3.754408661907416];
  const lo = 0.02425;
  const poly = (k: number[], x: number) => k.reduce((acc, v) => acc * x + v, 0);
  if (p < lo) { const q = Math.sqrt(-2 * Math.log(p)); return poly(c, q) / (poly(d, q) * q + 1); }
  if (p > 1 - lo) { const q = Math.sqrt(-2 * Math.log(1 - p)); return -poly(c, q) / (poly(d, q) * q + 1); }
  const q = p - 0.5, r = q * q;
  return (poly(a, r) * q) / (poly(b, r) * r + 1);
}

// Spread of the settlement value: the mean of the 60 one-second prints before
// settlement. With r of that minute still to come, the unknown part of the mean
// has variance r^3 / 3 (in per-minute units), plus the drift until the window opens.
export const settleSd = (spot: number, msLeft: number) =>
  spot * SIGMA * Math.sqrt(Math.max(msLeft / MIN - 1, 0) + Math.min(msLeft / MIN, 1) ** 3 / 3);

// ---- live messages -------------------------------------------------------

function history(seed: number, endAt: number): { price: Price; at: (t: number) => number } {
  const { gauss } = random(seed);
  const step = 5 * MIN;
  const last = Math.floor(endAt / step) * step;
  const pts: [number, number][] = [[last, SPOT]];
  for (let t = last - step; t >= last - 24 * HOUR; t -= step)
    pts.unshift([t, pts[0]![1] * (1 - SIGMA * Math.sqrt(5) * gauss())]);
  const at = (t: number) => {
    const i = Math.min(pts.length - 1, Math.max(0, Math.round((t - pts[0]![0]) / step)));
    return pts[i]![1];
  };
  return { price: { ...base(endAt), points: pts.map(([t, p]) => [iso(t), cents(p)]) }, at };
}

export function forecast(now: number, engineStatus: Forecast["engineStatus"], spot: number | null = SPOT): Forecast {
  const settlesAt = Math.ceil((now + 1) / HOUR) * HOUR;
  const f = { ...base(now), settlesAt: iso(settlesAt), modelVersion: MODEL_VERSION, engineStatus, spot };
  if (spot === null) return { ...f, quantiles: null, fan: [] };
  const sd = settleSd(spot, settlesAt - now);
  const quantiles = Array.from({ length: QUANTILES }, (_, i) => cents(spot + sd * invPhi((i + 0.5) / QUANTILES)));
  const times: number[] = [];
  for (let t = now; t < settlesAt; t += MIN) times.push(t);
  times.push(settlesAt);
  const band = (z: number, t: number) =>
    cents(spot + z * (t === settlesAt ? sd : spot * SIGMA * Math.sqrt((t - now) / MIN)));
  const fan = times.map((t) => ({
    at: iso(t), q05: band(-1.6449, t), q25: band(-0.6745, t), q75: band(0.6745, t), q95: band(1.6449, t),
  }));
  return { ...f, quantiles, fan };
}

function ticks(endAt: number, price24hAgo: number): Tick[] {
  const { gauss } = random(7);
  return [-20_000, -10_000, 0].map((dt) => {
    const price = cents(SPOT * (1 + 0.00008 * gauss()));
    return { at: iso(endAt + dt), price, change24hPct: Math.round((price / price24hAgo - 1) * 10000) / 100 };
  });
}

function signals(at: (t: number) => number, generatedAt: number, keepKalshi: boolean): Signals {
  const { u, gauss } = random(23);
  const out: Signal[] = [];
  for (let settle = Math.floor(generatedAt / HOUR) * HOUR; settle > generatedAt - 24 * HOUR; settle -= HOUR) {
    let value: number | undefined; // an hour settles at one value, shared by its signals
    for (const minutesBefore of [30, 15]) {
      if (u() < 0.5) continue;
      const madeAt = settle - minutesBefore * MIN + 11_000;
      const p0 = at(madeAt);
      const sd = settleSd(p0, settle - madeAt);
      const level = Math.round((p0 + 0.9 * sd * gauss()) / 100) * 100;
      const pAbove = 1 - Phi((level - p0) / sd);
      const side = u() < 0.5 ? "above" : "below";
      const draw = gauss(); // drawn for every signal, so the other sample numbers stay as they were
      value ??= cents(at(settle) + 4 * draw);
      const won = side === "above" ? value >= level : value < level;
      const s: Signal = {
        madeAt: iso(madeAt), settledAt: iso(settle), side,
        modelProbability: Math.round((side === "above" ? pAbove : 1 - pAbove) * 1000) / 1000, won,
      };
      out.push(keepKalshi ? { ...s, level, settlementValue: value } : s);
    }
  }
  out.sort((a, b) => Date.parse(a.madeAt) - Date.parse(b.madeAt));
  return { ...base(generatedAt), signals: out };
}

// ---- report files ---------------------------------------------------------

// `days` full New York days ending the day before `today`, then `today` so
// far: `todayHours` settlements (12 AM onward). Today's draws come last, so
// the full days are the same whatever todayHours is.
// Results are drawn in dollars per event and published as percentages of a $25
// bankroll (the paper account's, Decision 69), as R does.
const BANKROLL = 25;
const pct = (usd: number) => cents((usd / BANKROLL) * 100);

export function book(seed: number, days: number, edge: number, losingTail = 0, todayHours = 0, today = "2026-12-27"): Book {
  const { u, gauss } = random(seed);
  const end = Date.parse(`${today}T00:00:00Z`) - 24 * HOUR;
  const perEvent: number[] = [];
  const rows: Book["days"] = [];
  for (let i = days - 1; i >= 0; i--) {
    const events = 6 + Math.floor(u() * 14);
    const mean = i < losingTail ? -0.1 : edge;
    const xs = Array.from({ length: events }, () => pct(mean + 0.42 * gauss()));
    const sum = () => cents(xs.reduce((a, b) => a + b, 0));
    if (i < losingTail && sum() >= 0) xs[events - 1] = cents(xs[events - 1]! - sum() - pct(0.05)); // force a losing day
    perEvent.push(...xs);
    rows.push({ date: iso(end - i * 24 * HOUR).slice(0, 10), events, netPct: sum() });
  }
  if (todayHours > 0) {
    const events = 1 + Math.floor((u() * 14 * todayHours) / 24);
    const mean = losingTail ? -0.1 : edge;
    const xs = Array.from({ length: events }, () => pct(mean + 0.42 * gauss()));
    perEvent.push(...xs);
    rows.push({ date: today, events, netPct: cents(xs.reduce((a, b) => a + b, 0)) });
  }
  return { days: rows, summary: summarize(rows, perEvent) };
}

// What R will compute: totals, mean per event with a 95% range, largest fall from a peak (all in percent).
function summarize(days: Book["days"], perEvent: number[]): Book["summary"] {
  const events = days.reduce((n, d) => n + d.events, 0);
  const netPct = cents(days.reduce((n, d) => n + d.netPct, 0));
  let cum = 0, peak = 0, maxDrawdownPct = 0;
  for (const d of days) { cum += d.netPct; peak = Math.max(peak, cum); maxDrawdownPct = Math.max(maxDrawdownPct, peak - cum); }
  if (events === 0) return { netPct: 0, events: 0, meanPerEventPct: null, ci95Pct: null, maxDrawdownPct: 0 };
  const mean = netPct / events;
  const sd = Math.sqrt(perEvent.reduce((s, x) => s + (x - mean) ** 2, 0) / Math.max(perEvent.length - 1, 1));
  const half = 1.96 * sd / Math.sqrt(events);
  const r4 = (x: number) => Math.round(x * 10000) / 10000;
  return { netPct, events, meanPerEventPct: r4(mean), ci95Pct: [r4(mean - half), r4(mean + half)], maxDrawdownPct: cents(maxDrawdownPct) };
}

const emptyBook: Book = { days: [], summary: summarize([], []) };

export function portfolio(live: Book, paper: Book, settled = SETTLED): Portfolio {
  return { ...base(settled + REPORT_LAG), settledThrough: iso(settled), live, paper };
}

// About 7 forecasts per settled hour. The 95% range is a Wilson interval on the
// effective count (forecasts / 7), standing in for R's clustered range.
export function calibration(generatedAt: number | string = DAILY_AT): Calibration {
  const { u, gauss } = random(41);
  const perEvent = 7;
  const r3 = (x: number) => Math.round(x * 1000) / 1000;
  const bins = Array.from({ length: 10 }, (_, k) => {
    const forecast = r3(0.05 + 0.1 * k + 0.01 * (u() - 0.5));
    const observed = r3(Math.min(1, Math.max(0, forecast + 0.022 * gauss())));
    const n = 150 + Math.floor(u() * 170) + (k === 0 || k === 9 ? 120 : 0);
    const m = n / perEvent, z = 1.96, mid = (observed + (z * z) / (2 * m)) / (1 + (z * z) / m);
    const half = (z / (1 + (z * z) / m)) * Math.sqrt((observed * (1 - observed)) / m + (z * z) / (4 * m * m));
    return { forecast, observed, low: r3(Math.min(observed, mid - half)), high: r3(Math.max(observed, mid + half)), n };
  });
  const forecasts = bins.reduce((n, b) => n + b.n, 0);
  return { ...base(generatedAt), forecasts, events: Math.round(forecasts / perEvent), bins, coverage50: 0.487, coverage90: 0.884 };
}

const emptyCalibration: Calibration = { ...base(DAILY_AT), forecasts: 0, events: 0, bins: [], coverage50: null, coverage90: null };

// ---- scenarios ------------------------------------------------------------

export const scenarios: Scenario[] = [
  { name: "normal", label: "Normal", now: iso(NOW), note: "Live feed, 18½ minutes to settlement, both books trading." },
  { name: "settling", label: "Final minute", now: iso(SETTLE - 40_000), note: "Inside the 60-second settlement window; the forecast freezes." },
  { name: "waiting", label: "Between hours", now: iso(SETTLE + 25_000), note: "The hour has settled and the next forecast hasn't arrived." },
  { name: "stale", label: "Feed delayed", now: iso(NOW), note: "The last forecast is 3 minutes old." },
  { name: "halted", label: "Trading halted", now: iso(NOW), note: "The engine stopped trading (a risk limit); forecasts still arrive." },
  { name: "off", label: "Engine off", now: iso(NOW), note: "No forecast is being published." },
  { name: "no-trades", label: "No live trades yet", now: iso(NOW), note: "The live book is empty; only paper results exist." },
  { name: "losing-streak", label: "Losing streak", now: iso(NOW), note: "Paper trading has lost money for the last 14 days." },
  { name: "restricted", label: "Kalshi fields removed", now: iso(NOW), note: "Signals without strike levels or settlement values." },
  { name: "report-late", label: "Record update late", now: iso(NOW), note: `The hourly portfolio update is ${LATE_BY} hours late.` },
  { name: "fresh-start", label: "Just launched", now: iso(NOW), note: "No settled forecasts, trades or signals yet: every empty state at once." },
];

export function buildFixtures(): Map<string, unknown> {
  const files = new Map<string, unknown>();
  const today = 11; // settlements from 12 AM through 10 AM ET
  const books = (hours: number) => ({ live: book(3, 38, 0.02, 0, hours), paper: book(5, 56, 0.014, 0, hours) });
  const onTime = books(today), late = books(today - LATE_BY);
  const cal = calibration();

  for (const s of scenarios) {
    const now = Date.parse(s.now);
    const feedAt = s.name === "stale" ? now - 3 * MIN : now;
    const h = history(11, feedAt - 30_000);
    const f =
      s.name === "settling" ? forecast(now - 400, "settling")
      : s.name === "waiting" ? forecast(SETTLE - 1_000, "ok")
      : s.name === "halted" ? forecast(feedAt - 600, "halted")
      : s.name === "off" ? forecast(feedAt - 600, "off", null)
      : forecast(feedAt - 600, "ok");
    const live: Envelope[] = [
      { type: "history", data: h.price },
      { type: "signals", data: s.name === "fresh-start" ? { ...base(feedAt - 30_000), signals: [] } : signals(h.at, feedAt - 30_000, s.name !== "restricted") },
      { type: "forecast", data: f },
      ...ticks(feedAt - 4_000, h.price.points[0]![1]).map((t): Envelope => ({ type: "tick", data: t })),
    ];
    const b = s.name === "report-late" ? late : onTime;
    const paper = s.name === "losing-streak" ? book(5, 56, 0.014, 14, today) : b.paper;
    const settled = s.name === "report-late" ? SETTLED - LATE_BY * HOUR : SETTLED;
    files.set(`${s.name}/live.json`, live);
    const fresh = s.name === "fresh-start";
    files.set(`${s.name}/portfolio.json`, portfolio(s.name === "no-trades" || fresh ? emptyBook : b.live, fresh ? emptyBook : paper, settled));
    files.set(`${s.name}/calibration.json`, fresh ? emptyCalibration : cal);
  }
  files.set("index.json", scenarios);
  return files;
}

// JSON with arrays of plain values kept on one line, so the files are easy to read by hand.
export function format(value: unknown, indent = ""): string {
  const inner = indent + "  ";
  if (Array.isArray(value)) {
    if (value.length === 0) return "[]";
    if (value.every((v) => v === null || typeof v !== "object")) return `[${value.map((v) => JSON.stringify(v)).join(", ")}]`;
    return `[\n${value.map((v) => inner + format(v, inner)).join(",\n")}\n${indent}]`;
  }
  if (value !== null && typeof value === "object") {
    const entries = Object.entries(value);
    if (entries.length === 0) return "{}";
    return `{\n${entries.map(([k, v]) => `${inner}${JSON.stringify(k)}: ${format(v, inner)}`).join(",\n")}\n${indent}}`;
  }
  return JSON.stringify(value);
}
