import { describe, expect, it } from "vitest";
import type { Price, Tick } from "../data/schema.ts";
import { indexAt, priceAt, priceSeries, sinceTime } from "./series.ts";

const history: Price = {
  schemaVersion: 1, generatedAt: "2026-12-27T15:40:30Z", isSample: true,
  points: [["2026-12-27T15:30:00Z", 100], ["2026-12-27T15:35:00Z", 110], ["2026-12-27T15:40:00Z", 120]],
};
const tick = (at: string, price: number): Tick => ({ at, price, change24hPct: null });
const ms = (t: string) => Date.parse(t);

describe("price series", () => {
  it("appends only ticks newer than the history", () => {
    const s = priceSeries(history, [tick("2026-12-27T15:39:00Z", 1), tick("2026-12-27T15:41:00Z", 121), tick("2026-12-27T15:41:00Z", 999)]);
    expect(s.map(([, p]) => p)).toEqual([100, 110, 120, 121]);
  });

  it("interpolates between points and refuses outside them", () => {
    const s = priceSeries(history, []);
    expect(priceAt(s, ms("2026-12-27T15:32:30Z"))).toBeCloseTo(105, 12);
    expect(priceAt(s, ms("2026-12-27T15:40:00Z"))).toBe(120);
    expect(priceAt(s, ms("2026-12-27T15:29:59Z"))).toBeNull();
    expect(priceAt(s, ms("2026-12-27T15:40:01Z"))).toBeNull();
  });

  it("finds indexes and keeps one point before a range starts", () => {
    const s = priceSeries(history, []);
    expect(indexAt(s, ms("2026-12-27T15:36:00Z"))).toBe(1);
    expect(indexAt(s, ms("2026-12-27T15:00:00Z"))).toBe(-1);
    expect(sinceTime(s, ms("2026-12-27T15:37:00Z")).map(([, p]) => p)).toEqual([110, 120]);
  });
});
