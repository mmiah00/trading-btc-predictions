import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import type { Envelope, Forecast } from "../../data/schema.ts";
import { chartHeight, chartLayout, dotPositions, DOT_R, minuteTicks, nextHour, zoomHeight } from "./layout.ts";
import { sliderRange } from "./level.ts";

const live = JSON.parse(readFileSync(new URL("../../../public/fixtures/normal/live.json", import.meta.url), "utf8")) as Envelope[];
const f = live.find((m): m is Extract<Envelope, { type: "forecast" }> => m.type === "forecast")!.data as Forecast;
const q = f.quantiles!;
const now = Date.parse(f.generatedAt);
const settlesAt = Date.parse(f.settlesAt);

describe.each([320, 390, 700, 1040, 1600])("layout at %ipx", (width) => {
  const height = chartHeight(width);
  const L = chartLayout({ width, height, now, hours: 12, settlesAt, values: [49300, 50400, ...q] });

  it("puts past, fan and dots in order inside the frame", () => {
    expect(L.left).toBeGreaterThan(0);
    expect(L.left).toBeLessThan(L.nowX);
    expect(L.nowX).toBeLessThan(L.settleX);
    expect(L.settleX).toBeLessThan(L.right);
    expect(L.right).toBeLessThanOrEqual(width);
    expect(L.settleX - L.nowX).toBeGreaterThanOrEqual(56);
    expect(L.right - L.settleX).toBeGreaterThanOrEqual(64);
  });

  it("joins the past and the future at Now, and ends the fan at settlement", () => {
    expect(L.past(now)).toBeCloseTo(L.nowX, 9);
    expect(L.future(now)).toBeCloseTo(L.nowX, 9);
    expect(L.future(settlesAt)).toBeCloseTo(L.settleX, 9);
    expect(L.past(now - 12 * 3_600_000)).toBeCloseTo(L.left, 9);
  });

  it("fits every value inside the plot", () => {
    for (const v of [49300, 50400, ...q]) {
      expect(L.y(v)).toBeGreaterThanOrEqual(L.top - 1e-9);
      expect(L.y(v)).toBeLessThanOrEqual(L.bottom + 1e-9);
    }
  });

  it("lines the dots up with the fan's end on the shared scale", () => {
    const dots = dotPositions(q, L.y, L.settleX, L.right - L.settleX);
    expect(dots).toHaveLength(50);
    const end = f.fan.at(-1)!;
    // the 5th and 95th percentile dots sit within one row of the fan's outer edges
    expect(Math.abs(dots[2]!.y - L.y(end.q05))).toBeLessThanOrEqual(DOT_R + 1);
    expect(Math.abs(dots[47]!.y - L.y(end.q95))).toBeLessThanOrEqual(DOT_R + 1);
    for (const d of dots) {
      expect(Math.abs(d.y - L.y(d.value))).toBeLessThanOrEqual(DOT_R + 1);
      expect(d.x - DOT_R).toBeGreaterThanOrEqual(L.settleX);
      expect(d.x + DOT_R).toBeLessThanOrEqual(L.right + 1e-9);
    }
  });
});

describe.each([320, 390, 700, 1040, 1600])("zoomed layout (Next hour) at %ipx", (width) => {
  const r = sliderRange(q);
  const normal = chartLayout({ width, height: chartHeight(width), now, hours: 12, settlesAt, values: [...q, r.min, r.max] });
  const L = chartLayout({ width, height: zoomHeight(width), now, hours: 0.5, settlesAt, values: [...q], zoom: true });
  const step = (x: typeof L) => x.yTicks[1]! - x.yTicks[0]!;

  it("gives the forecast most of the width, still in order", () => {
    expect((L.settleX - L.nowX) / (L.settleX - L.left)).toBeGreaterThan(0.6);
    expect(L.left).toBeLessThan(L.nowX);
    expect(L.settleX).toBeLessThan(L.right);
    expect(L.past(now - 30 * 60_000)).toBeCloseTo(L.left, 9);
    expect(L.future(settlesAt)).toBeCloseTo(L.settleX, 9);
  });

  it("draws a finer price scale than the normal view, with every outcome inside", () => {
    expect(step(L)).toBeLessThan(step(normal));
    expect(L.yTicks.length).toBeGreaterThanOrEqual(5);
    for (const v of q) {
      expect(L.y(v)).toBeGreaterThanOrEqual(L.top - 1e-9);
      expect(L.y(v)).toBeLessThanOrEqual(L.bottom + 1e-9);
    }
  });
});

describe("minute ticks", () => {
  const from = Date.parse("2026-12-29T20:03:00Z"), to = Date.parse("2026-12-29T21:00:00Z");
  it("sit on round minutes, as far apart as the space needs", () => {
    const ten = minuteTicks(from, to, 10); // 5 minutes would be 50px, under the 56px gap
    expect(ten[0]).toBe(Date.parse("2026-12-29T20:10:00Z"));
    expect(ten.at(-1)).toBe(to);
    expect(new Set(ten.slice(1).map((t, i) => t - ten[i]!))).toEqual(new Set([600_000]));
    expect(minuteTicks(from, to, 20)[1]! - minuteTicks(from, to, 20)[0]!).toBe(300_000);
    expect(minuteTicks(from, to, 1)).toEqual([]);
  });
});

describe("layout edge cases", () => {
  it("uses the next hour when the forecast's hour has passed", () => {
    const L = chartLayout({ width: 800, height: 360, now: settlesAt + 25_000, hours: 3, settlesAt, values: [1, 2] });
    expect(L.settlesAt).toBe(nextHour(settlesAt + 25_000));
    expect(L.settlesAt).toBe(settlesAt + 3_600_000);
  });

  it("copes with no values at all", () => {
    const L = chartLayout({ width: 800, height: 360, now, hours: 3, settlesAt, values: [] });
    expect(L.yTicks.length).toBeGreaterThan(1);
  });

  it("squeezes a crowded row instead of spilling out", () => {
    const narrow = Array.from({ length: 50 }, (_, i) => 49880 + i * 0.01); // the final minute: all in one row
    const dots = dotPositions(narrow, () => 100, 500, 64);
    for (const d of dots) expect(d.x + DOT_R).toBeLessThanOrEqual(564 + 1e-9);
  });
});
