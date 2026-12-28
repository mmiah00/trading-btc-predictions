import { describe, expect, it } from "vitest";
import type { Envelope } from "../../src/data/schema.ts";
import { sampleReports } from "./reports.ts";
import { Sim } from "./sim.ts";

const t = (s: string) => Date.parse(s);

describe("the simulator", () => {
  // From 9:58:30 to 11:01:00 a.m. in New York: across two settlements.
  const start = t("2026-12-28T14:58:30Z");
  const end = t("2026-12-28T16:01:00Z");
  const sim = new Sim(start);
  const sent: [number, Envelope][] = [];
  const first = sim.messages(start, true);
  for (let now = start + 1000; now <= end; now += 1000) for (const m of sim.messages(now)) sent.push([now, m]);
  const of = <T extends Envelope["type"]>(type: T) =>
    sent.filter((x): x is [number, Extract<Envelope, { type: T }>] => x[1].type === type);

  it("sends everything on connecting", () => {
    expect(first.map((m) => m.type)).toEqual(["history", "signals", "forecast", "tick"]);
  });

  it("sends a forecast every second, ticks every 10 s, signals every minute, history every 5 min", () => {
    const seconds = (end - start) / 1000;
    expect(of("forecast")).toHaveLength(seconds);
    expect(of("tick").every(([now]) => now % 10_000 === 0)).toBe(true);
    expect(of("signals").every(([now]) => now % 60_000 === 0)).toBe(true);
    expect(of("history").every(([now]) => now % 300_000 === 0)).toBe(true);
    expect(of("history")[0]![1].data.points).toHaveLength(289);
  });

  it("settles each hour: the final minute, then the next hour's forecast", () => {
    const at = (s: string) => of("forecast").find(([now]) => now === t(s))![1].data;
    expect(at("2026-12-28T14:59:00Z")).toMatchObject({ engineStatus: "settling", settlesAt: "2026-12-28T15:00:00Z" });
    expect(at("2026-12-28T14:58:59Z").engineStatus).toBe("ok");
    expect(at("2026-12-28T15:00:00Z")).toMatchObject({ engineStatus: "ok", settlesAt: "2026-12-28T16:00:00Z" });
  });

  it("publishes an hour's signals once it settles, and never changes them", () => {
    const lists = of("signals").map(([now, m]) => [now, m.data.signals] as const);
    const before = lists.find(([now]) => now === t("2026-12-28T15:59:00Z"))![1];
    const after = lists.find(([now]) => now === t("2026-12-28T16:00:00Z"))![1];
    const later = lists.at(-1)![1];
    expect(before.every((s) => t(s.settledAt) <= t("2026-12-28T15:00:00Z"))).toBe(true);
    const newHour = after.filter((s) => s.settledAt === "2026-12-28T16:00:00Z");
    expect(after.slice(0, after.length - newHour.length)).toEqual(before.slice(before.length - (after.length - newHour.length)));
    expect(later).toEqual(after);
  });

  it("follows a halted or stopped engine", () => {
    const s = new Sim(start, "halted");
    expect(s.forecast(start).engineStatus).toBe("halted");
    s.setEngine("off");
    expect(s.forecast(start)).toMatchObject({ engineStatus: "off", spot: null, quantiles: null, fan: [] });
  });
});

describe("sample reports", () => {
  it.each([
    ["a normal hour", "2026-12-28T15:10:00Z", "2026-12-28T15:00:00Z"],
    ["minutes after a settlement, before the rebuild", "2026-12-28T15:02:00Z", "2026-12-28T14:00:00Z"],
    ["after the 11 PM settlement", "2026-12-29T04:30:00Z", "2026-12-29T04:00:00Z"],
    ["just after midnight", "2026-12-29T05:20:00Z", "2026-12-29T05:00:00Z"],
    ["the spring-forward day", "2027-03-14T12:30:00Z", "2027-03-14T12:00:00Z"],
    ["the fall-back day", "2027-11-07T06:30:00Z", "2027-11-07T06:00:00Z"],
  ])("pass the contract: %s", (_, now, through) => {
    const r = sampleReports(t(now));
    expect(r["portfolio.json"].settledThrough).toBe(through);
    expect(t(r["portfolio.json"].generatedAt)).toBeLessThanOrEqual(t(now));
    expect(t(r["calibration.json"].generatedAt)).toBeLessThanOrEqual(t(now));
    expect(t(now) - t(r["calibration.json"].generatedAt)).toBeLessThan(30 * 3_600_000);
  });
});
