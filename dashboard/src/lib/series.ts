// The price line: the 24-hour history (5-minute steps) with live ticks
// appended after its last point. The older part looks smoother than the newest.
import type { Price, Tick } from "../data/schema.ts";

export type Point = [t: number, price: number];

export function priceSeries(history: Price | undefined, ticks: readonly Tick[]): Point[] {
  const out: Point[] = (history?.points ?? []).map(([t, p]) => [Date.parse(t), p]);
  let last = out.at(-1)?.[0] ?? -Infinity;
  for (const tick of ticks) {
    const t = Date.parse(tick.at);
    if (t > last) {
      out.push([t, tick.price]);
      last = t;
    }
  }
  return out;
}

// Index of the last point at or before t (-1 if none).
export function indexAt(series: readonly Point[], t: number): number {
  let lo = 0, hi = series.length - 1, ans = -1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (series[mid]![0] <= t) { ans = mid; lo = mid + 1; } else hi = mid - 1;
  }
  return ans;
}

// Price at time t, interpolated between points; null outside the series.
export function priceAt(series: readonly Point[], t: number): number | null {
  const i = indexAt(series, t);
  if (i < 0) return null;
  const a = series[i]!, b = series[i + 1];
  if (!b) return a[0] === t ? a[1] : null;
  return a[1] + ((t - a[0]) / (b[0] - a[0])) * (b[1] - a[1]);
}

// The points from `from` on, plus the one just before it so the line reaches the edge.
export function sinceTime(series: readonly Point[], from: number): Point[] {
  const i = Math.max(0, indexAt(series, from));
  return series.slice(i);
}
