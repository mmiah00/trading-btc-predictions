// The chance of settling above a price level, read off the 50 published
// quantiles (values at probabilities (i + 0.5) / 50). The page only
// interpolates between numbers the model sent; it does no model math.
export type Above = { p: number; bound: "exact" | "atLeast" | "atMost" };

export function probAbove(level: number, q: readonly number[]): Above {
  const n = q.length;
  const probAt = (i: number) => (i + 0.5) / n;
  if (level < q[0]!) return { p: 1 - probAt(0), bound: "atLeast" };
  if (level > q[n - 1]!) return { p: 1 - probAt(n - 1), bound: "atMost" };
  const hi = q.findIndex((v) => v >= level);
  if (hi === 0) return { p: 1 - probAt(0), bound: "exact" };
  const lo = hi - 1;
  const w = (level - q[lo]!) / (q[hi]! - q[lo]! || 1);
  return { p: 1 - (probAt(lo) + w * (probAt(hi) - probAt(lo))), bound: "exact" };
}

// "42%", or "more than 99%" / "less than 1%" beyond the outermost quantiles.
export function chanceText(a: Above): string {
  if (a.bound === "atLeast") return `more than ${Math.round(a.p * 100)}%`;
  if (a.bound === "atMost") return `less than ${Math.max(1, Math.round(a.p * 100))}%`;
  return `${Math.round(a.p * 100)}%`;
}

// The value at probability p, interpolated between neighbouring quantiles (used for the median).
export function quantileAt(p: number, q: readonly number[]): number {
  const n = q.length;
  const x = Math.min(Math.max(p * n - 0.5, 0), n - 1);
  const lo = Math.floor(x), hi = Math.min(lo + 1, n - 1);
  return q[lo]! + (x - lo) * (q[hi]! - q[lo]!);
}
