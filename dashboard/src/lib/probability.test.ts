import { describe, expect, it } from "vitest";
import { chanceText, probAbove, quantileAt } from "./probability.ts";

// 50 evenly spaced quantiles: 100, 102, ..., 198
const q = Array.from({ length: 50 }, (_, i) => 100 + 2 * i);

describe("probAbove", () => {
  it("gives bounds beyond the outermost quantiles", () => {
    expect(probAbove(50, q)).toEqual({ p: 0.99, bound: "atLeast" });
    expect(probAbove(500, q).bound).toBe("atMost");
    expect(probAbove(500, q).p).toBeCloseTo(0.01, 12);
  });

  it("is exact at each quantile", () => {
    for (let i = 0; i < 50; i++) expect(probAbove(q[i]!, q).p).toBeCloseTo(1 - (i + 0.5) / 50, 12);
  });

  it("interpolates in the middle", () => {
    expect(probAbove(149, q).p).toBeCloseTo(0.5, 12); // halfway between the 25th and 26th quantiles
    expect(probAbove(101, q).p).toBeCloseTo(1 - 0.02, 12);
  });

  it("never rises as the level rises", () => {
    let last = 1;
    for (let level = 90; level <= 210; level += 0.37) {
      const p = probAbove(level, q).p;
      expect(p).toBeLessThanOrEqual(last + 1e-12);
      last = p;
    }
  });

  it("handles repeated quantiles", () => {
    const flat = [...q.slice(0, 20), ...Array(10).fill(140), ...q.slice(30)];
    expect(probAbove(140, flat).bound).toBe("exact");
    expect(Number.isFinite(probAbove(140, flat).p)).toBe(true);
  });
});

describe("chanceText and quantileAt", () => {
  it("says more than or less than at the ends", () => {
    expect(chanceText(probAbove(50, q))).toBe("more than 99%");
    expect(chanceText(probAbove(500, q))).toBe("less than 1%");
    expect(chanceText(probAbove(149, q))).toBe("50%");
  });

  it("reads the median and the outer quantiles", () => {
    expect(quantileAt(0.5, q)).toBeCloseTo(149, 12);
    expect(quantileAt(0.05, q)).toBeCloseTo(104, 12);
    expect(quantileAt(0, q)).toBe(100);
    expect(quantileAt(1, q)).toBe(198);
  });
});
