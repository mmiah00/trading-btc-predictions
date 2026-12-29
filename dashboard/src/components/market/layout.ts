// Geometry for the price chart. The past, the forecast fan and the outcome dots
// sit side by side and share ONE vertical scale, so a price is at the same
// height in every layer. The past and the future have separate time scales
// (hours versus minutes), split at "Now".
import { scaleLinear, scaleTime, type ScaleLinear, type ScaleTime } from "d3-scale";

export const DOT_R = 4; // 8px outcome dots
export const DOT_RING = 2; // surface ring around each dot
const MARGIN = { top: 28, right: 10, bottom: 30 };
const HOUR = 3_600_000;

export type Layout = {
  width: number;
  height: number;
  left: number; // past starts
  nowX: number; // past ends, fan starts
  settleX: number; // fan ends, dots start
  right: number; // dots end
  top: number;
  bottom: number;
  from: number;
  now: number;
  settlesAt: number;
  past: ScaleTime<number, number>;
  future: ScaleTime<number, number>;
  y: ScaleLinear<number, number>;
  yTicks: number[];
};

const clamp = (x: number, lo: number, hi: number) => Math.min(hi, Math.max(lo, x));

export const chartHeight = (width: number) => Math.round(clamp(width * 0.46, 300, 440));
// The "Next hour" view is taller, so its finer price scale has room.
export const zoomHeight = (width: number) => Math.round(clamp(width * 0.56, 340, 560));

// The next settlement after `now` (top of the next hour) when no forecast says otherwise.
export const nextHour = (now: number) => Math.floor(now / HOUR) * HOUR + HOUR;

export function chartLayout(o: {
  width: number;
  height: number;
  now: number;
  hours: number;
  settlesAt: number;
  values: number[]; // every price that must fit: the visible line, the forecast, the level range
  zoom?: boolean; // the "Next hour" view: the forecast takes most of the width and the price scale is finer
}): Layout {
  const { width, height, now } = o;
  const left = width < 480 ? 56 : 68;
  const right = width - MARGIN.right;
  const dotsW = clamp(width * 0.15, 64, 150);
  const settleX = right - dotsW;
  // phones give the forecast a bigger share, so its label and shape stay readable
  const fanW = o.zoom ? Math.max(56, (settleX - left) * (width < 560 ? 0.62 : 0.66)) : clamp((settleX - left) * (width < 560 ? 0.36 : 0.24), 56, 280);
  const nowX = settleX - fanW;
  const from = now - o.hours * HOUR;
  const settlesAt = o.settlesAt > now ? o.settlesAt : nextHour(now);

  const vals = o.values.filter(Number.isFinite);
  const lo = vals.length ? Math.min(...vals) : 0;
  const hi = vals.length ? Math.max(...vals) : 1;
  const pad = (hi - lo) * 0.06 || 50;
  const top = MARGIN.top, bottom = height - MARGIN.bottom;
  // zoomed, a gridline about every 56px instead of five in all
  const count = o.zoom ? Math.round(clamp((bottom - top) / 56, 5, 9)) : 5;
  const y = scaleLinear().domain([lo - pad, hi + pad]).range([bottom, top]).nice(count);

  return {
    width, height, left, nowX, settleX, right, top, bottom, from, now, settlesAt,
    past: scaleTime().domain([from, now]).range([left, nowX]),
    future: scaleTime().domain([now, settlesAt]).range([nowX, settleX]),
    y,
    yTicks: y.ticks(o.zoom ? count : height < 340 ? 4 : 5),
  };
}

const MINUTE = 60_000;

// Clock times on round minutes from `from` to `to`, every 5, 10, 15 or 30
// minutes: the first step that leaves at least `gap` pixels between labels at
// `perMinute` pixels a minute. None if even 30 minutes is too tight.
export function minuteTicks(from: number, to: number, perMinute: number, gap = 56): number[] {
  const step = [5, 10, 15, 30].find((m) => m * perMinute >= gap);
  if (!step) return [];
  const ticks: number[] = [];
  for (let t = Math.ceil(from / (step * MINUTE)) * step * MINUTE; t <= to; t += step * MINUTE) ticks.push(t);
  return ticks;
}

export type Dot = { x: number; y: number; value: number; index: number };

// A dot plot of the 50 outcomes: each dot sits in the pixel row nearest its
// price, and dots in the same row line up left to right, squeezing together
// only when a row is too full for the space.
export function dotPositions(quantiles: readonly number[], y: (v: number) => number, x0: number, width: number): Dot[] {
  const row = 2 * DOT_R + DOT_RING;
  const rows = new Map<number, number[]>();
  quantiles.forEach((v, i) => {
    const r = Math.round(y(v) / row);
    rows.set(r, [...(rows.get(r) ?? []), i]);
  });
  const dots: Dot[] = [];
  const room = Math.max(0, width - 2 * DOT_R - 8);
  for (const [r, idx] of rows) {
    const step = idx.length > 1 ? Math.min(row, room / (idx.length - 1)) : 0;
    idx.forEach((i, k) => dots.push({ x: x0 + 6 + DOT_R + k * step, y: r * row, value: quantiles[i]!, index: i }));
  }
  return dots.sort((a, b) => a.index - b.index);
}
