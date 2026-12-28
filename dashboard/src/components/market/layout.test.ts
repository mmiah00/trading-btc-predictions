import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import type { Envelope, Forecast } from "../../data/schema.ts";
import { chartHeight, chartLayout, dotPositions, DOT_R, nextHour } from "./layout.ts";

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
