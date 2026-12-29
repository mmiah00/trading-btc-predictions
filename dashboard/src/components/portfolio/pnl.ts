import type { Book } from "../../data/schema.ts";
import { dateTime } from "../../lib/format.ts";

const DAY = 86_400_000;

export const pnlHeight = (w: number) => Math.round(Math.min(320, Math.max(220, w * 0.34)));

// One point per day: that day's result and the running total after it, in
// percent of the bankroll. `open` marks a day still in progress (its later
// settlements haven't happened).
export type PnlPoint = { t: number; events: number; netPct: number; total: number; start?: true; open?: true };

const toHundredths = (v: number) => Math.round(v * 100) / 100;

// The running total by day, starting from 0% the day before the first one, so
// the line begins at break-even. Totals are kept to a hundredth of a percent.
// `openDate` is the day still in progress, if any.
export function cumulative(days: Book["days"], openDate?: string): PnlPoint[] {
  if (days.length === 0) return [];
  let total = 0;
  const start: PnlPoint = { t: dateTime(days[0]!.date) - DAY, events: 0, netPct: 0, total: 0, start: true };
  return [
    start,
    ...days.map((d) => {
      total = toHundredths(total + d.netPct);
      return { t: dateTime(d.date), events: d.events, netPct: d.netPct, total, ...(d.date === openDate && { open: true as const }) };
    }),
  ];
}

// Where the largest fall from a peak happened, as indexes into the points, so
// the chart can mark it. The amount shown is always the report's own number.
export function largestFall(points: PnlPoint[]): { from: number; to: number } | null {
  let peak = 0, worst = 0, span: { from: number; to: number } | null = null;
  points.forEach((p, i) => {
    if (p.total > points[peak]!.total) peak = i;
    const fall = points[peak]!.total - p.total;
    if (fall > worst + 1e-9) {
      worst = fall;
      span = { from: peak, to: i };
    }
  });
  return span;
}

// The nearest real day (never the starting point) to time t.
export function nearestDay(points: PnlPoint[], t: number): number {
  let best = 1;
  for (let i = 2; i < points.length; i++) if (Math.abs(points[i]!.t - t) < Math.abs(points[best]!.t - t)) best = i;
  return best;
}
