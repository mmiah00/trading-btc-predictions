import type { Calibration } from "../../data/schema.ts";
import { percent } from "../../lib/format.ts";

export type Bin = Calibration["bins"][number];

export const TICKS = [0, 0.25, 0.5, 0.75, 1];
export const pct = (p: number) => percent(p * 100, 0);

// Dot area follows the bin's forecast count, from 4px to 12px in radius.
export const dotRadius = (n: number, maxN: number) => Math.max(4, Math.sqrt(n / maxN) * 12);

export function describeBin(b: Bin): { title: string; detail: string } {
  return {
    title: `Model said ${pct(b.forecast)}: happened ${percent(b.observed * 100)}`,
    detail: `95% range ${pct(b.low)} to ${pct(b.high)} · ${b.n.toLocaleString("en-US")} forecasts`,
  };
}
