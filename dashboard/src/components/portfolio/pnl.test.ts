import { describe, expect, it } from "vitest";
import { buildFixtures, scenarios } from "../../../scripts/fixtures.ts";
import { Portfolio } from "../../data/schema.ts";
import { dateLabel, dateLong, dateTime } from "../../lib/format.ts";
import { cumulative, largestFall, nearestDay } from "./pnl.ts";

const files = buildFixtures();
const books = scenarios.flatMap((s) => {
  const p = Portfolio.parse(files.get(`${s.name}/portfolio.json`));
  return [[`${s.name} live`, p.live], [`${s.name} paper`, p.paper]] as const;
});

describe("report dates", () => {
  it("never slip a day, whatever the visitor's time zone", () => {
    expect(dateLabel(dateTime("2026-12-26"))).toBe("Dec 26");
    expect(dateLong(dateTime("2026-12-26"))).toBe("Sat, Dec 26");
    expect(dateLabel(dateTime("2026-11-01"))).toBe("Nov 1");
  });
});

describe("cumulative", () => {
  it("is empty without days", () => {
    expect(cumulative([])).toEqual([]);
  });

  it("starts at $0 the day before the first day and adds each day to the cent", () => {
    const pts = cumulative([
      { date: "2026-12-01", events: 3, netPct: 0.1 },
      { date: "2026-12-02", events: 2, netPct: 0.2 },
      { date: "2026-12-04", events: 1, netPct: -0.05 },
    ]);
    expect(pts.map((p) => p.total)).toEqual([0, 0.1, 0.3, 0.25]);
    expect(pts[0]!.start).toBe(true);
    expect(dateLabel(pts[0]!.t)).toBe("Nov 30");
    expect(dateLabel(pts[3]!.t)).toBe("Dec 4");
  });

  it.each(books.filter(([, b]) => b.days.length))("ends at the report's net result (%s)", (_, b) => {
    expect(cumulative(b.days).at(-1)!.total).toBeCloseTo(b.summary.netPct, 2);
  });
});

describe("largestFall", () => {
  it("is null when the total never falls", () => {
    expect(largestFall(cumulative([{ date: "2026-12-01", events: 1, netPct: 1 }]))).toBeNull();
  });

  // The chart shades where the fall happened; its size must match the report's number.
  it.each(books.filter(([, b]) => b.summary.maxDrawdownPct > 0))("marks a fall the size the report gives (%s)", (_, b) => {
    const pts = cumulative(b.days);
    const span = largestFall(pts)!;
    expect(span.from).toBeLessThan(span.to);
    expect(pts[span.from]!.total - pts[span.to]!.total).toBeCloseTo(b.summary.maxDrawdownPct, 2);
  });
});

describe("nearestDay", () => {
  it("picks the closest day and never the $0 starting point", () => {
    const pts = cumulative([
      { date: "2026-12-01", events: 1, netPct: 1 },
      { date: "2026-12-02", events: 1, netPct: 1 },
    ]);
    expect(nearestDay(pts, pts[0]!.t)).toBe(1);
    expect(nearestDay(pts, pts[2]!.t + 1e9)).toBe(2);
    expect(nearestDay(pts, pts[1]!.t + 1000)).toBe(1);
  });
});
