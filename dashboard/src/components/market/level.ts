import { quantileAt } from "../../lib/probability.ts";

// The slider spans the 50 outcomes plus a margin, in round steps.
export function sliderRange(q: readonly number[]) {
  const lo = q[0]!, hi = q[q.length - 1]!, span = hi - lo;
  const step = [1, 2, 5, 10, 25, 50, 100].find((s) => span / s <= 80) ?? 100;
  return { min: Math.floor((lo - 0.3 * span) / step) * step, max: Math.ceil((hi + 0.3 * span) / step) * step, step };
}

// A sensible first level: the round $100 strike nearest the middle, if it sits
// inside the spread; otherwise the middle itself.
export function defaultLevel(q: readonly number[], step: number) {
  const mid = quantileAt(0.5, q);
  const strike = Math.round(mid / 100) * 100;
  return strike >= q[5]! && strike <= q[q.length - 6]! ? strike : Math.round(mid / step) * step;
}
