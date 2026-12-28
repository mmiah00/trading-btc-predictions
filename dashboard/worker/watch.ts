// The private run's watch (dashboard-build-plan.md, milestone 8). The relay tells it about every message it passes
// on and asks it once a minute what visitors would be seeing. It keeps each problem a visitor would have noticed, with
// its start and end, for 30 days; explains the expected ones; and says when one has lasted long enough to raise the
// alert. Kept free of Cloudflare types so it can be tested on its own.
import { CALIBRATION_LATE_MS, FORECAST_STALE_MS, PORTFOLIO_LATE_MS, PRICE_DELAYED_MS } from "../src/lib/freshness.ts";

export const HISTORY_LATE_MS = 15 * 60_000; // the 24-hour line comes every 5 minutes: three missed
// The paper record's last settled hour normally trails by minutes; it falls behind only when Kalshi hasn't
// published a settlement value, and the page doesn't call that late (the file is still rebuilt on time).
export const STALLED_MS = 3 * 3_600_000;
export const ALERT_AFTER_MS = 3 * 60_000; // an unexplained problem this long raises the alert
export const REFUSED_ALERT_MS = 15 * 60_000; // a refused message keeps the alert up this long
export const KEEP_MS = 30 * 86_400_000;
export const SHOW_MS = 14 * 86_400_000; // /status covers two weeks, the length of the private run
const MERGE_MS = 60_000; // the same problem again within a minute continues the last one
const REFUSED_MERGE_MS = 3_600_000; // refusals within an hour are counted together
const RESTART_MS = 90_000; // short problems this soon after the relay starts are put down to the restart
const RESTART_SHORT_MS = 2 * 60_000; // ... if they were over within this (a deploy takes seconds); longer is a real problem
const DISCONNECTED_AFTER_MS = 30_000; // after a restart, the publisher has this long to reconnect

export type Kind =
  | "delayed"
  | "off"
  | "halted"
  | "price"
  | "history"
  | "portfolio"
  | "calibration"
  | "stalled"
  | "refused"
  | "disconnected";

export const WHAT: Record<Kind, string> = {
  delayed: "no forecast arriving (the page said Delayed)",
  off: "the forecast was off (the page said Offline)",
  halted: "a release hour (the page said Trading halted)",
  price: "no price arriving (the page said Price delayed)",
  history: "the 24-hour line stopped updating",
  portfolio: "the paper record was late (the page said Update late)",
  calibration: "the calibration was late",
  stalled: "the paper record stopped at an earlier hour (a settlement value missing from Kalshi?)",
  refused: "the relay refused messages or files that failed the data contract",
  disconnected: "the publisher was not connected",
};

export type Incident = { kind: Kind; start: number; end: number | null; count?: number; note?: string };
type Last = { forecast?: number; tick?: number; history?: number };
export type Saved = {
  since: number;
  starts: number[];
  incidents: Incident[];
  // When the relay goes down these carry the record across: the arrival times, and whether the publisher was there.
  last?: Last;
  engine?: string;
  publisher?: boolean;
  pinged?: { at: number; ok: boolean };
  version?: string; // the Worker version that saved it
};

const etParts = new Intl.DateTimeFormat("en-US", {
  timeZone: "America/New_York",
  weekday: "short",
  hour: "2-digit",
  minute: "2-digit",
  hourCycle: "h23",
});
// Kalshi pauses for maintenance on Thursdays, 3 to 5 AM New York time; its index stops with it. The same window, with
// the same margins, as the server's health check (recorder/deploy/ops/health.sh).
export function kalshiMaintenance(t: number): boolean {
  const p = Object.fromEntries(etParts.formatToParts(new Date(t)).map((x) => [x.type, x.value]));
  const hm = Number(p.hour) * 100 + Number(p.minute);
  return p.weekday === "Thu" && hm >= 255 && hm < 515;
}

const iso = (t: number) => new Date(t).toISOString().replace(/\.\d{3}Z$/, "Z");
const minutes = (ms: number) => Math.round(ms / 6_000) / 10;

export class Watch {
  readonly since: number; // when the watch began: the start of the private run
  private starts: number[]; // when the relay started, each time
  private incidents: Incident[]; // oldest first; an open one has no end, and there is at most one open of each kind
  private last: Last = {};
  private engine: string | undefined;
  private reports: { portfolio?: number; calibration?: number; settledThrough?: number } = {};
  private publisher = false;
  private dirty = true;
  // When this copy began watching: messages are timed from here until the first of each arrives.
  private readonly baseline: number;
  pinged = { at: 0, ok: true }; // the last check-in with the alert service
  private readonly version: string | undefined;

  // A restart (a deploy or a setting changed, which Cloudflare does keeping the connections open, or Cloudflare
  // moving the relay) means data was flowing until now: the record starts timing afresh. Two other ways this copy
  // can begin carry on from the saved arrival times instead, as the gaps they show are real:
  //   - waking from hibernation, which happens only after 10 seconds with no message;
  //   - starting cold (`coldStart`, no connections) after Cloudflare unloaded the relay with nothing connected.
  // `version` is the Worker version: a new one is a restart.
  constructor(saved: Saved | undefined, now: number, coldStart = true, version?: string) {
    this.since = saved?.since ?? now;
    this.version = version;
    const restarted =
      !saved || (version !== undefined && saved.version !== version) || (coldStart && saved.publisher !== false);
    this.starts = restarted ? [...(saved?.starts ?? []), now] : saved.starts;
    this.incidents = saved?.incidents ?? [];
    if (saved && !restarted) {
      this.last = { ...saved.last };
      this.engine = saved.engine;
    }
    this.pinged = saved?.pinged ?? this.pinged;
    this.baseline = now;
  }

  // ---- What the relay passed on ----

  forecast(now: number, engine: string): void {
    this.arrived("delayed", this.last.forecast, FORECAST_STALE_MS, now);
    this.last.forecast = now;
    this.engine = engine;
    for (const k of ["off", "halted"] as const) {
      if (engine === k) this.begin(k, now);
      else this.finish(k, now);
    }
  }

  tick(now: number): void {
    this.arrived("price", this.last.tick, PRICE_DELAYED_MS, now);
    this.last.tick = now;
  }

  history(now: number): void {
    this.arrived("history", this.last.history, HISTORY_LATE_MS, now);
    this.last.history = now;
  }

  // A report file's generatedAt as last saved, and for the paper record its last settled hour.
  report(name: "portfolio" | "calibration", generatedAt: number, settledThrough?: number): void {
    this.reports[name] = generatedAt;
    if (settledThrough !== undefined) this.reports.settledThrough = settledThrough;
  }

  refused(now: number, reason: string): void {
    const prev = this.lastOf("refused");
    if (prev && now - (prev.end ?? prev.start) < REFUSED_MERGE_MS) {
      prev.count = (prev.count ?? 1) + 1;
      prev.end = now;
      prev.note = reason.slice(0, 200); // the latest reason: what is wrong now
    } else {
      this.incidents.push({ kind: "refused", start: now, end: now, count: 1, note: reason.slice(0, 200) });
    }
    this.dirty = true;
  }

  publisherConnected(now: number): void {
    this.publisher = true;
    this.finish("disconnected", now);
  }

  publisherGone(now: number): void {
    this.publisher = false;
    this.begin("disconnected", now);
  }

  // ---- Once a minute ----

  check(now: number): void {
    const late = (kind: Kind, last: number | undefined, limit: number) => {
      const from = (last ?? this.baseline) + limit;
      if (now > from) this.begin(kind, from);
    };
    late("delayed", this.last.forecast, FORECAST_STALE_MS);
    late("price", this.last.tick, PRICE_DELAYED_MS);
    late("history", this.last.history, HISTORY_LATE_MS);
    for (const [name, limit] of [
      ["portfolio", PORTFOLIO_LATE_MS],
      ["calibration", CALIBRATION_LATE_MS],
    ] as const) {
      const at = this.reports[name];
      if (at === undefined) continue;
      if (now - at > limit) this.begin(name, at + limit);
      else this.finish(name, at); // a new file arrived: the page stopped saying so then
    }
    const through = this.reports.settledThrough;
    if (through !== undefined) {
      if (now - through > STALLED_MS) this.begin("stalled", through + STALLED_MS);
      else this.finish("stalled", this.reports.portfolio ?? now);
    }
    if (!this.publisher && now - this.baseline > DISCONNECTED_AFTER_MS) this.begin("disconnected", this.baseline);
    // Forget what is over a month old.
    const keep = this.incidents.filter((i) => i.end === null || i.end >= now - KEEP_MS);
    if (keep.length !== this.incidents.length) {
      this.incidents = keep;
      this.dirty = true;
    }
    const starts = this.starts.filter((t, i) => t >= now - KEEP_MS || i === this.starts.length - 1);
    if (starts.length !== this.starts.length) {
      this.starts = starts;
      this.dirty = true;
    }
  }

  // Why an incident needn't worry anyone, if it is one of the expected kinds. A restart explains only a short
  // problem, and the maintenance window only one that stays inside it, so a real fault starting then still counts.
  explain(i: Incident, now: number): string | undefined {
    if (i.kind === "halted") return "a scheduled release: paper trading skips the hour";
    if (i.end !== null && i.end - i.start <= RESTART_SHORT_MS && this.starts.some((s) => i.start >= s && i.start - s < RESTART_MS))
      return "the relay restarted (a deploy, or Cloudflare moving it)";
    if ((i.kind === "delayed" || i.kind === "off" || i.kind === "history") && kalshiMaintenance(i.start) && kalshiMaintenance(i.end ?? now))
      return "Kalshi's weekly maintenance (Thursdays, 3 to 5 AM New York time)";
    return undefined;
  }

  // What may have caused it: the publisher disconnected at the time.
  private cause(i: Incident, now: number): string | undefined {
    if (i.kind === "refused") return i.note;
    if (i.kind === "disconnected" || i.kind === "halted") return undefined;
    const end = i.end ?? now;
    const gone = this.incidents.some((d) => d.kind === "disconnected" && d.start <= end && (d.end ?? now) >= i.start);
    return gone ? "the publisher was not connected" : undefined;
  }

  // Whether to raise the alert: an unexplained problem that has lasted, or a refusal in the last 15 minutes.
  alert(now: number): { ok: boolean; problems: string[] } {
    const problems: string[] = [];
    for (const i of this.incidents) {
      if (i.kind === "disconnected" || i.kind === "halted") continue; // the problems it causes are listed
      if (i.kind === "refused") {
        if (now - (i.end ?? i.start) < REFUSED_ALERT_MS) problems.push(`${i.count ?? 1} refused since ${iso(i.start)}: ${i.note}`);
        continue;
      }
      if (i.end !== null || now - i.start < ALERT_AFTER_MS || this.explain(i, now)) continue;
      const cause = this.cause(i, now);
      problems.push(`${WHAT[i.kind]} since ${iso(i.start)}${cause ? `; ${cause}` : ""}`);
    }
    return { ok: problems.length === 0, problems };
  }

  // The record for /status.
  status(now: number) {
    const age = (t: number | undefined, unit: number) => (t === undefined ? null : Math.round(((now - t) / unit) * 10) / 10);
    const recent = this.incidents.filter((i) => (i.end ?? now) >= now - SHOW_MS);
    const totals: Partial<Record<Kind, { count: number; minutes: number; unexplainedMinutes: number }>> = {};
    for (const i of recent) {
      const t = (totals[i.kind] ??= { count: 0, minutes: 0, unexplainedMinutes: 0 });
      const span = Math.max(0, (i.end ?? now) - Math.max(i.start, now - SHOW_MS));
      t.count += i.count ?? 1;
      t.minutes = minutes(t.minutes * 60_000 + span);
      if (!this.explain(i, now)) t.unexplainedMinutes = minutes(t.unexplainedMinutes * 60_000 + span);
    }
    const fresh = this.last.forecast !== undefined && now - this.last.forecast <= FORECAST_STALE_MS;
    return {
      now: iso(now),
      watchingSince: iso(this.since),
      relayStarted: iso(this.starts.at(-1)!),
      publisherConnected: this.publisher,
      forecast: fresh ? this.engine : "delayed",
      ages: {
        forecastSeconds: age(this.last.forecast, 1000),
        priceSeconds: age(this.last.tick, 1000),
        historyMinutes: age(this.last.history, 60_000),
        portfolioMinutes: age(this.reports.portfolio, 60_000),
        calibrationHours: age(this.reports.calibration, 3_600_000),
      },
      alert: this.alert(now),
      lastCheckIn: this.pinged.at ? { at: iso(this.pinged.at), ok: this.pinged.ok } : null,
      lastTwoWeeks: totals,
      incidents: recent
        .slice()
        .reverse()
        .map((i) => ({
          kind: i.kind,
          what: WHAT[i.kind],
          start: iso(i.start),
          end: i.end === null ? null : iso(i.end),
          minutes: minutes((i.end ?? now) - i.start),
          ...(i.count ? { count: i.count } : {}),
          ...(this.explain(i, now) ? { explained: this.explain(i, now) } : {}),
          ...(this.cause(i, now) ? { cause: this.cause(i, now) } : {}),
        })),
    };
  }

  // What to save, and whether the record changed since the last time this was asked.
  save(): Saved {
    return {
      since: this.since,
      starts: this.starts,
      incidents: this.incidents,
      last: this.last,
      ...(this.engine ? { engine: this.engine } : {}),
      publisher: this.publisher,
      pinged: this.pinged,
      ...(this.version ? { version: this.version } : {}),
    };
  }

  takeChanged(): boolean {
    const d = this.dirty;
    this.dirty = false;
    return d;
  }

  markChanged(): void {
    this.dirty = true;
  }

  // ---- Keeping the record ----

  // A message after a silence: the problem lasted from when the page started saying so until now.
  private arrived(kind: Kind, last: number | undefined, limit: number, now: number): void {
    const from = (last ?? this.baseline) + limit;
    if (now > from) this.begin(kind, from);
    this.finish(kind, now);
  }

  private begin(kind: Kind, start: number): void {
    if (this.openOf(kind)) return;
    const prev = this.lastOf(kind);
    if (prev && prev.end !== null && start - prev.end <= MERGE_MS) prev.end = null; // the same problem, continued
    else this.incidents.push({ kind, start, end: null });
    this.dirty = true;
  }

  private finish(kind: Kind, end: number): void {
    const open = this.openOf(kind);
    if (!open) return;
    open.end = Math.max(open.start, end);
    this.dirty = true;
  }

  private openOf(kind: Kind): Incident | undefined {
    const i = this.lastOf(kind);
    return i && i.end === null ? i : undefined;
  }

  private lastOf(kind: Kind): Incident | undefined {
    for (let k = this.incidents.length - 1; k >= 0; k--) if (this.incidents[k]!.kind === kind) return this.incidents[k];
    return undefined;
  }
}
