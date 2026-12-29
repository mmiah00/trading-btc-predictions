import { line } from "d3-shape";
import { useMemo, useState, type KeyboardEvent, type PointerEvent } from "react";
import type { Forecast, Signal } from "../../data/schema.ts";
import { clockET, hourET, minuteET, money, timeET } from "../../lib/format.ts";
import { indexAt, priceAt, sinceTime, type Point } from "../../lib/series.ts";
import { ForecastFan } from "./ForecastFan.tsx";
import { chartLayout, DOT_R, minuteTicks } from "./layout.ts";
import { QuantileDots } from "./QuantileDots.tsx";
import { describeSignal } from "./describe.ts";
import { SignalMarkers, type Placed } from "./SignalMarkers.tsx";
import { ChartTip, type TipRow } from "../shared/ChartTip.tsx";
import ui from "../shared/Chart.module.css";
import styles from "./PriceChart.module.css";

const HOUR = 3_600_000;
const h23 = new Intl.DateTimeFormat("en-US", { hour: "numeric", hourCycle: "h23", timeZone: "America/New_York" });

// live: draw the forecast; grey: draw it greyed (delayed); hidden: don't draw it.
export type ForecastMode = "live" | "grey" | "hidden";

type Props = {
  width: number;
  height: number;
  now: number;
  hours: number;
  zoom?: boolean; // the "Next hour" view: half an hour of history and a wide forecast on a finer scale
  series: Point[];
  forecast?: Forecast;
  mode: ForecastMode;
  note?: string; // said over the forecast area when it is greyed or hidden
  signals: Signal[];
  level: number | null;
  levelRange: [number, number] | null; // kept inside the chart so dragging never rescales it (not when zoomed)
  chance: string | null;
};

type Hover = { kind: "past"; i: number } | { kind: "future"; i: number } | { kind: "dots" } | null;
type Tip = { x: number; rows: TipRow[] };

// Bitcoin's price, the settled signals, the forecast fan and the 50 outcomes,
// all on one vertical scale. The browser only draws what it was sent.
export function PriceChart(p: Props) {
  const { width, height, now, hours, series, forecast, mode, signals, level } = p;
  const zoom = p.zoom ?? false;
  const showFan = mode !== "hidden" && forecast !== undefined;
  const q = showFan ? forecast.quantiles : null;
  const from = now - hours * HOUR;
  const visible = useMemo(() => sinceTime(series, from).filter(([t]) => t <= now), [series, from, now]);

  const L = useMemo(() => {
    const fan = showFan ? forecast.fan : [];
    return chartLayout({
      width, height, now, hours, zoom,
      settlesAt: forecast ? Date.parse(forecast.settlesAt) : 0,
      values: [
        ...visible.map(([, v]) => v),
        ...(q ? [q[0]!, q[q.length - 1]!] : []),
        ...fan.flatMap((b) => [b.q05, b.q95]),
        // zoomed, the scale fits the forecast itself; a level beyond it is marked at the edge
        ...(showFan && p.levelRange && !zoom ? p.levelRange : []),
      ],
    });
  }, [width, height, now, hours, zoom, forecast, showFan, q, visible, p.levelRange]);

  // the history line is the costly part; it only changes when the data or the size does
  const path = useMemo(() => line<Point>().x(([t]) => L.past(t)).y(([, v]) => L.y(v))(visible) ?? "", [visible, L]);

  const placed = useMemo<Placed[]>(
    () =>
      signals.flatMap((s, k) => {
        const t = Date.parse(s.madeAt);
        const v = t >= from && t <= now ? priceAt(series, t) : null;
        return v === null ? [] : [{ signal: s, x: L.past(t), y: L.y(v), key: `${s.madeAt}#${k}` }];
      }),
    [signals, series, from, now, L],
  );

  const [hover, setHover] = useState<Hover>(null);
  const [active, setActive] = useState<string | null>(null);
  const fan = showFan ? forecast.fan : [];

  const nearestPast = (t: number) => {
    const i = Math.max(0, indexAt(visible, t));
    const next = visible[i + 1];
    return next && Math.abs(next[0] - t) < Math.abs(visible[i]![0] - t) ? i + 1 : i;
  };
  const nearestFan = (t: number) =>
    fan.reduce((best, b, i) => (Math.abs(Date.parse(b.at) - t) < Math.abs(Date.parse(fan[best]!.at) - t) ? i : best), 0);

  const onMove = (e: PointerEvent<SVGRectElement>) => {
    const box = e.currentTarget.ownerSVGElement!.getBoundingClientRect();
    const x = e.clientX - box.left;
    if (x <= L.nowX && visible.length) setHover({ kind: "past", i: nearestPast(L.past.invert(x).getTime()) });
    else if (x <= L.settleX && fan.length) setHover({ kind: "future", i: nearestFan(L.future.invert(x).getTime()) });
    else if (x > L.settleX && q) setHover({ kind: "dots" });
    else setHover(null);
  };

  // Keyboard: left and right step through the price points, then the forecast.
  const stops = visible.length + fan.length;
  const pos = hover?.kind === "past" ? hover.i : hover?.kind === "future" ? visible.length + hover.i : visible.length - 1;
  const go = (k: number) => {
    const n = Math.min(stops - 1, Math.max(0, k));
    setHover(n < visible.length ? { kind: "past", i: n } : { kind: "future", i: n - visible.length });
  };
  const onKey = (e: KeyboardEvent<SVGRectElement>) => {
    const step = e.shiftKey ? 12 : 1;
    const moves: Record<string, number> = { ArrowLeft: pos - step, ArrowRight: pos + step, Home: 0, End: stops - 1 };
    const to = moves[e.key];
    if (to === undefined || stops === 0) return;
    e.preventDefault();
    go(to);
  };

  let tip: Tip | null = null;
  let crossX: number | null = null;
  let crossDot: [number, number] | null = null;
  const activeSignal = placed.find((s) => s.key === active);
  if (activeSignal) {
    const d = describeSignal(activeSignal.signal);
    tip = { x: activeSignal.x, rows: [{ value: d.title, label: d.detail }] };
  } else if (hover?.kind === "past" && visible[hover.i]) {
    const [t, v] = visible[hover.i]!;
    crossX = L.past(t);
    crossDot = [crossX, L.y(v)];
    tip = { x: crossX, rows: [{ value: money(v, 0), label: timeET(t) }] };
  } else if (hover?.kind === "future" && fan[hover.i]) {
    const b = fan[hover.i]!;
    const t = Date.parse(b.at);
    crossX = L.future(t);
    const when = t >= L.settlesAt ? `at settlement, ${timeET(t)}` : `by ${timeET(t)}`;
    tip = {
      x: crossX,
      rows: [
        { value: `${money(b.q25, 0)} – ${money(b.q75, 0)}`, label: `half of outcomes ${when}` },
        { value: `${money(b.q05, 0)} – ${money(b.q95, 0)}`, label: "9 in 10 outcomes" },
      ],
    };
  } else if (hover?.kind === "dots" && q) {
    const above = level === null ? null : q.filter((v) => v > level).length;
    tip = {
      x: L.settleX,
      rows: [
        above === null
          ? { value: "50 outcomes", label: "each dot is a 1-in-50 outcome at settlement" }
          : { value: `${above} of 50`, label: `outcomes above ${money(level!, 0)} at settlement` },
      ],
    };
  }

  // hour ticks along the past, on New York hours, at least 56px apart; zoomed,
  // clock times along the past and the forecast, one step for both
  const perHour = (L.nowX - L.left) / hours;
  const every = [1, 3, 6, 12].find((e) => e * perHour >= 56) ?? 24;
  const timeTicks: { t: number; x: number }[] = [];
  if (zoom) {
    const perMinute = Math.min(perHour / 60, (L.settleX - L.nowX) / ((L.settlesAt - now) / 60_000));
    for (const t of minuteTicks(from, L.settlesAt, perMinute)) {
      const x = t <= now ? L.past(t) : L.future(t);
      const clear = t <= now ? x > L.left + 18 && x < L.nowX - 40 : x > L.nowX + 40 && x < L.settleX - 40;
      if (clear) timeTicks.push({ t, x });
    }
  } else {
    for (let t = Math.ceil(from / HOUR) * HOUR; t < now; t += HOUR)
      if (Number(h23.format(t)) % every === 0 && L.past(t) > L.left + 18 && L.past(t) < L.nowX - 40) timeTicks.push({ t, x: L.past(t) });
  }

  const last = visible.at(-1);
  const [yLow, yHigh] = L.y.domain() as [number, number];
  const offChart = level !== null && showFan ? (level > yHigh ? "above" : level < yLow ? "below" : null) : null;
  const levelY = level !== null && showFan && !offChart ? L.y(level) : null;
  // the latest price goes above or below its dot, whichever side the line leaves clear
  const endBelow = useMemo(() => {
    if (!last) return false;
    const x = L.past(last[0]), y = L.y(last[1]);
    const hits = (top: number, bottom: number) =>
      visible.filter(([t, v]) => L.past(t) > x - 60 && L.past(t) < x - 4 && L.y(v) > top && L.y(v) < bottom).length;
    return hits(y + 6, y + 22) < hits(y - 24, y - 8);
  }, [last, visible, L]);

  return (
    <>
      <svg width={width} height={height} className={`${ui.svg} ${styles.chart}`} role="group" aria-label="Bitcoin price, settled signals and the forecast range to the next settlement">
        <defs>
          <clipPath id="past-clip">
            <rect x={L.left} y={0} width={L.nowX - L.left} height={height} />
          </clipPath>
        </defs>

        {/* grid and axes */}
        {L.yTicks.map((v) => (
          <g key={v}>
            <line x1={L.left} x2={L.right} y1={L.y(v)} y2={L.y(v)} className={ui.grid} />
            <text x={L.left - 10} y={L.y(v)} className={ui.tick} textAnchor="end" dominantBaseline="middle">{money(v, 0)}</text>
          </g>
        ))}
        {[L.nowX, L.settleX].map((x) => <line key={x} x1={x} x2={x} y1={L.top - 10} y2={L.bottom} className={ui.axis} />)}
        <text x={L.left} y={14} className={styles.region}>{zoom ? (L.nowX - L.left >= 100 ? "Past 30 min" : "30 min") : `Past ${hours} hours`}</text>
        <text x={L.nowX + 8} y={14} className={styles.region}>Forecast</text>
        <text x={L.settleX + 8} y={14} className={styles.region}>Outcomes</text>
        {timeTicks.map(({ t, x }) => (
          <text key={t} x={x} y={height - 8} className={ui.tick} textAnchor="middle">{zoom ? minuteET(t) : hourET(t)}</text>
        ))}
        <text x={L.nowX} y={height - 8} className={styles.now} textAnchor="middle">Now</text>
        <text x={L.settleX} y={height - 8} className={ui.tick} textAnchor="middle">{clockET(L.settlesAt)}</text>

        {/* the forecast */}
        {showFan && <ForecastFan fan={forecast.fan} L={L} dim={mode === "grey"} />}
        {q && <QuantileDots quantiles={q} L={L} level={level} dim={mode === "grey"} />}
        {levelY !== null && (
          <g data-layer="level">
            <line x1={L.nowX} x2={L.right} y1={levelY} y2={levelY} className={styles.level} />
            <text x={L.nowX + 8} y={levelY - 7} className={styles.levelText}>
              {money(level!, 0)}{p.chance && L.settleX - L.nowX >= 130 ? ` · ${p.chance} above` : ""}
            </text>
          </g>
        )}
        {offChart && (
          <text x={L.nowX + 8} y={offChart === "above" ? L.top + 4 : L.bottom - 6} className={styles.levelText} data-layer="level-off">
            {offChart === "above" ? "\u2191" : "\u2193"} {money(level!, 0)}{p.chance ? ` · ${p.chance} above` : ""}
          </text>
        )}

        {/* the past */}
        <path d={path} className={styles.price} clipPath="url(#past-clip)" data-layer="price" />
        {last && (
          <g>
            <circle cx={L.past(last[0])} cy={L.y(last[1])} r={DOT_R} className={styles.endDot} />
            <text x={L.past(last[0]) - 8} y={L.y(last[1]) + (endBelow ? 18 : -10)} className={styles.endText} textAnchor="end">{money(last[1], 0)}</text>
          </g>
        )}

        {/* crosshair and pointer layer, then the signals above it so they take the pointer */}
        {crossX !== null && <line x1={crossX} x2={crossX} y1={L.top - 10} y2={L.bottom} className={ui.cross} />}
        {crossDot && <circle cx={crossDot[0]} cy={crossDot[1]} r={DOT_R} className={styles.crossDot} />}
        <rect
          x={L.left}
          y={L.top - 10}
          width={L.right - L.left}
          height={L.bottom - L.top + 10}
          className={ui.overlay}
          tabIndex={0}
          aria-label="Chart. Use the left and right arrow keys to read prices and the forecast."
          onPointerMove={onMove}
          onPointerDown={onMove}
          onPointerLeave={() => setHover(null)}
          onFocus={() => go(visible.length - 1)}
          onBlur={() => setHover(null)}
          onKeyDown={onKey}
        />
        <SignalMarkers placed={placed} active={active} onActivate={setActive} />
      </svg>

      {mode !== "live" && p.note && (
        <div
          className={styles.note}
          data-mode={mode}
          style={{ left: L.nowX + 1, top: L.top, width: L.right - L.nowX - 1, height: L.bottom - L.top }}
        >
          <p>{p.note}</p>
        </div>
      )}

      {tip && <ChartTip x={tip.x} top={L.top} width={width} rows={tip.rows} />}
    </>
  );
}
