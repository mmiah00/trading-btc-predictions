import { readdirSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { schemaFor } from "../../scripts/check.ts";
import { Calibration, Envelope, Forecast, Portfolio, Signals, Tick, dayOpen, nyDate } from "./schema.ts";

const root = new URL("../../public/fixtures/", import.meta.url);
const read = (path: string): unknown => JSON.parse(readFileSync(new URL(path, root), "utf8"));
const index = read("index.json") as { name: string }[];
const files = ["index.json", ...index.flatMap((s) => ["live", "portfolio", "calibration"].map((f) => `${s.name}/${f}.json`))];
const live = (name: string) => read(`${name}/live.json`) as Envelope[];
const message = <T extends Envelope["type"]>(name: string, type: T) =>
  live(name).find((m) => m.type === type) as Extract<Envelope, { type: T }>;
const clone = <T>(x: T): T => structuredClone(x);

describe("fixtures", () => {
  it("has a folder for every listed state and nothing else", () => {
    const dirs = readdirSync(root, { withFileTypes: true }).filter((d) => d.isDirectory()).map((d) => d.name);
    expect(dirs.sort()).toEqual(index.map((s) => s.name).sort());
  });

  it.each(files)("%s passes its schema", (path) => {
    const r = schemaFor(path).safeParse(read(path));
    expect(r.success, r.success ? "" : r.error.message).toBe(true);
  });

  it("marks every file as sample data", () => {
    for (const s of index) {
      for (const m of live(s.name)) if ("isSample" in m.data) expect(m.data.isSample).toBe(true);
      expect((read(`${s.name}/portfolio.json`) as { isSample: boolean }).isSample).toBe(true);
      expect((read(`${s.name}/calibration.json`) as { isSample: boolean }).isSample).toBe(true);
    }
  });

  it("drops the Kalshi-derived fields in the restricted state", () => {
    const text = readFileSync(new URL("restricted/live.json", root), "utf8");
    expect(text).not.toMatch(/"level"|"settlementValue"/);
    expect(message("normal", "signals").data.signals.every((s) => s.level !== undefined)).toBe(true);
  });

  it("leaves the live book empty in the no-trades state", () => {
    const p = Portfolio.parse(read("no-trades/portfolio.json"));
    expect(p.live.days).toEqual([]);
    expect(p.live.summary.meanPerEventUsd).toBeNull();
  });
});

describe("schema rejects", () => {
  it("an extra field anywhere", () => {
    const f = clone(message("normal", "forecast").data);
    expect(Forecast.safeParse({ ...f, ask: 0.42 }).success).toBe(false);
    expect(Forecast.safeParse({ ...f, fan: [{ ...f.fan[1]!, ask: 0.42 }] }).success).toBe(false);

    const t = clone(message("normal", "tick").data);
    expect(Tick.safeParse({ ...t, ask: 0.42 }).success).toBe(false);

    const s = clone(message("normal", "signals").data);
    s.signals[0] = { ...s.signals[0]!, fill_price: 0.42 } as never;
    expect(Signals.safeParse(s).success).toBe(false);

    const p = clone(read("normal/portfolio.json")) as { paper: { summary: Record<string, unknown> } };
    p.paper.summary.ask = 0.42;
    expect(Portfolio.safeParse(p).success).toBe(false);

    expect(Envelope.safeParse({ type: "tick", data: t, ask: 0.42 }).success).toBe(false);
  });

  it("an unknown message type", () => {
    expect(Envelope.safeParse({ type: "quote", data: {} }).success).toBe(false);
  });

  it("quantiles out of order and fan bands out of order", () => {
    const f = clone(message("normal", "forecast").data);
    const q = [...f.quantiles!];
    [q[10], q[11]] = [q[11]!, q[10]!];
    expect(Forecast.safeParse({ ...f, quantiles: q }).success).toBe(false);
    expect(Forecast.safeParse({ ...f, quantiles: q.slice(1) }).success).toBe(false);
    const band = f.fan[5]!;
    expect(Forecast.safeParse({ ...f, fan: [{ ...band, q25: band.q75 + 1 }] }).success).toBe(false);
  });

  it("a signal before its hour has settled", () => {
    const s = clone(message("normal", "signals").data);
    const last = s.signals.at(-1)!;
    s.signals.push({ ...last, madeAt: "2026-12-27T15:30:11Z", settledAt: "2026-12-27T16:00:00Z" });
    expect(Signals.safeParse(s).success).toBe(false);
  });

  it("a day after the last settlement, an off-hour or future settledThrough, or a summary that doesn't match its days", () => {
    const p = Portfolio.parse(read("normal/portfolio.json"));
    const early = clone(p);
    early.paper.days.push({ date: "2026-12-28", events: 0, netUsd: 0 });
    expect(Portfolio.safeParse(early).success).toBe(false);
    expect(Portfolio.safeParse({ ...p, settledThrough: "2026-12-27T15:30:00Z" }).success).toBe(false);
    expect(Portfolio.safeParse({ ...p, settledThrough: "2026-12-27T16:00:00Z" }).success).toBe(false);
    const wrong = clone(p);
    wrong.paper.summary.netUsd += 1;
    expect(Portfolio.safeParse(wrong).success).toBe(false);
  });

  it("calibration bins that don't add up", () => {
    const c = Calibration.parse(read("normal/calibration.json"));
    expect(Calibration.safeParse({ ...c, forecasts: c.forecasts + 1 }).success).toBe(false);
    const outside = clone(c);
    outside.bins[2]!.high = outside.bins[2]!.observed - 0.01;
    expect(Calibration.safeParse(outside).success).toBe(false);
    expect(Calibration.safeParse({ ...c, bins: c.bins.toReversed() }).success).toBe(false);
    expect(Calibration.safeParse({ ...c, events: 0 }).success).toBe(false);
  });

  it("local times without a Z", () => {
    const t = clone(message("normal", "tick").data);
    expect(Tick.safeParse({ ...t, at: "2026-12-27T10:41:26-05:00" }).success).toBe(false);
  });
});

describe("New York days", () => {
  it("follow New York time in winter and summer", () => {
    expect(nyDate("2026-12-28T04:59:00Z")).toBe("2026-12-27"); // 11:59 PM EST
    expect(nyDate("2026-12-28T05:00:00Z")).toBe("2026-12-28");
    expect(nyDate("2026-07-01T03:59:00Z")).toBe("2026-06-30"); // 11:59 PM EDT
    expect(nyDate("2026-07-01T04:00:00Z")).toBe("2026-07-01");
  });

  it("stay open until the 11 PM settlement", () => {
    expect(dayOpen({ settledThrough: "2026-12-27T15:00:00Z" }, "2026-12-27")).toBe(true); // 10 AM
    expect(dayOpen({ settledThrough: "2026-12-28T04:00:00Z" }, "2026-12-27")).toBe(false); // 11 PM
    expect(dayOpen({ settledThrough: "2026-07-01T03:00:00Z" }, "2026-06-30")).toBe(false); // 11 PM EDT
    expect(dayOpen({ settledThrough: "2026-12-27T15:00:00Z" }, "2026-12-26")).toBe(false);
  });
});
