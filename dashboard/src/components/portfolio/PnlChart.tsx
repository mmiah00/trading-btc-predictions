import { scaleLinear, scaleUtc } from "d3-scale";
import { area, line } from "d3-shape";
import { useMemo, useState, type KeyboardEvent, type PointerEvent } from "react";
import { dateLabel, dateLong, percent } from "../../lib/format.ts";
import { ChartTip, type TipRow } from "../shared/ChartTip.tsx";
import ui from "../shared/Chart.module.css";
import { nearestDay, type PnlPoint } from "./pnl.ts";
import styles from "./Portfolio.module.css";

type Props = {
  width: number;
  height: number;
  points: PnlPoint[]; // from cumulative(): a 0% starting point, then one per day
  fall: { from: number; to: number } | null;
  fallPct: number; // the report's largest fall from a peak, in percent of the bankroll
  label: string;
};

// The running total after fees in percent of the bankroll, one point per day, against break-even.
export function PnlChart({ width, height, points, fall, fallPct, label }: Props) {
  const left = width < 480 ? 54 : 64, right = width - 12, top = 30, bottom = height - 28;

  const { x, y, yTicks, digits } = useMemo(() => {
    const totals = points.map((p) => p.total);
    const lo = Math.min(0, ...totals), hi = Math.max(0, ...totals), pad = (hi - lo || 1) * 0.08;
    const y = scaleLinear().domain([lo - pad, hi + pad]).nice(height < 260 ? 4 : 5).range([bottom, top]);
    const yTicks = y.ticks(height < 260 ? 4 : 5);
    const step = yTicks.length > 1 ? yTicks[1]! - yTicks[0]! : 1;
    const x = scaleUtc().domain([points[0]!.t, points.at(-1)!.t]).range([left, right]);
    return { x, y, yTicks, digits: step < 0.1 ? 2 : step < 1 ? 1 : 0 };
  }, [points, height, left, right, top, bottom]);

  // a day still in progress is drawn as a dashed last stretch
  const open = points.at(-1)?.open === true;
  const [path, openPath] = useMemo(() => {
    const draw = line<PnlPoint>().x((p) => x(p.t)).y((p) => y(p.total));
    return open ? [draw(points.slice(0, -1)) ?? "", draw(points.slice(-2)) ?? ""] : [draw(points) ?? "", ""];
  }, [points, x, y, open]);
  const wash = useMemo(() => area<PnlPoint>().x((p) => x(p.t)).y0(y(0)).y1((p) => y(p.total))(points) ?? "", [points, x, y]);

  const [hover, setHover] = useState<number | null>(null);
  const last = points.length - 1;
  const zeroY = y(0);
  const end = points[last]!;
  const endAbove = end.total >= 0; // which side of break-even the line ends on
  // "so far" when today is unfinished, if there is room; the dashed stretch says it too
  const endText = `${percent(end.total, 2, true)}${end.open && width >= 480 ? " so far" : ""}`;

  // Labels go where the line leaves them clear: the final total above or below
  // its dot, and break-even at whichever end and side is free.
  const labels = useMemo(() => {
    const yAt = (px: number) => {
      const t = x.invert(px).getTime();
      const i = points.findIndex((q) => q.t >= t);
      if (i <= 0) return y(points[0]!.total);
      const a = points[i - 1]!, b = points[i]!;
      return y(a.total + ((b.total - a.total) * (t - a.t)) / (b.t - a.t));
    };
    type Box = { x0: number; x1: number; y0: number; y1: number };
    const overlap = (p: Box, q: Box) => p.x0 < q.x1 && q.x0 < p.x1 && p.y0 < q.y1 && q.y0 < p.y1;
    // the largest fall's two markers are obstacles too
    const marks: Box[] = fall && fallPct > 0
      ? [points[fall.from]!, points[fall.to]!].map((q) => ({ x0: x(q.t) - 6, x1: x(q.t) + 6, y0: y(q.total) - 6, y1: y(q.total) + 6 }))
      : [];
    const cost = (bx: Box, avoid?: Box) => {
      let n = (avoid && overlap(bx, avoid) ? 100 : 0) + marks.filter((m) => overlap(bx, m)).length * 100;
      for (let px = Math.max(left, bx.x0); px < Math.min(right, bx.x1); px += 3) {
        const v = yAt(px);
        if (v > bx.y0 && v < bx.y1) n++;
      }
      return n;
    };
    const best = <T extends { box: Box }>(options: T[], avoid?: Box) =>
      options.reduce((m, o) => (cost(o.box, avoid) < cost(m.box, avoid) ? o : m));
    const box = (x0: number, x1: number, base: number): Box => ({ x0, x1, y0: base - 11, y1: base + 3 });

    const ex = x(end.t), ey = y(end.total);
    const endAt = best([ey - 10, ey + 18].map((base) => ({ base, box: box(ex - 8 - endText.length * 6.6, ex - 6, base) })));
    const w = 94, gap = [-7, 15]; // the label's width, with its halo
    const zero = best(
      [
        ...(endAbove ? gap.toReversed() : gap).map((d) => ({ x: right, anchor: "end" as const, base: zeroY + d, box: box(right - w, right, zeroY + d) })),
        ...gap.map((d) => ({ x: left + 6, anchor: "start" as const, base: zeroY + d, box: box(left + 6, left + 6 + w, zeroY + d) })),
      ],
      endAt.box,
    );
    return { end: endAt.base, zero };
  }, [points, x, y, end, endAbove, zeroY, left, right, endText, fall, fallPct]);

  const onMove = (e: PointerEvent<SVGRectElement>) => {
    const box = e.currentTarget.ownerSVGElement!.getBoundingClientRect();
    setHover(nearestDay(points, x.invert(e.clientX - box.left).getTime()));
  };
  const onKey = (e: KeyboardEvent<SVGRectElement>) => {
    const at = hover ?? last, step = e.shiftKey ? 7 : 1;
    const moves: Record<string, number> = { ArrowLeft: at - step, ArrowRight: at + step, Home: 1, End: last };
    const to = moves[e.key];
    if (to === undefined) return;
    e.preventDefault();
    setHover(Math.min(last, Math.max(1, to)));
  };

  const p = hover === null ? null : points[hover]!;
  const tip: TipRow[] | null = p && [
    { value: `${percent(p.total, 2, true)} in total`, label: `after ${dateLong(p.t)}${p.open ? ", so far" : ""}` },
    { value: `${percent(p.netPct, 2, true)} that day${p.open ? " so far" : ""}`, label: `${p.events} hourly ${p.events === 1 ? "event" : "events"}` },
  ];

  // date ticks at least 52px apart
  const xTicks = x
    .ticks(Math.max(4, Math.min(8, Math.floor((right - left) / 96))))
    .reduce<Date[]>((kept, t) => (kept.length && x(t) - x(kept.at(-1)!) < 52 ? kept : [...kept, t]), []);
  const fallBand = fall && fallPct > 0 ? { x0: x(points[fall.from]!.t), x1: x(points[fall.to]!.t) } : null;
  const fallText = `Largest fall from a peak: ${percent(fallPct, 2)}`;
  const fallRight = fallBand && fallBand.x0 > (left + right) / 2;

  return (
    <>
      <svg width={width} height={height} className={ui.svg} role="group" aria-label={label}>
        {/* the largest fall from a peak, shaded behind everything */}
        {fallBand && (
          <g data-layer="fall">
            <rect x={fallBand.x0} y={top} width={Math.max(1, fallBand.x1 - fallBand.x0)} height={bottom - top} className={styles.fall} />
            <text x={fallRight ? fallBand.x1 : fallBand.x0} y={top - 10} textAnchor={fallRight ? "end" : "start"} className={ui.tick}>
              {fallText}
            </text>
          </g>
        )}

        {yTicks.map((v) => (
          <g key={v}>
            <line x1={left} x2={right} y1={y(v)} y2={y(v)} className={ui.grid} />
            <text x={left - 10} y={y(v)} textAnchor="end" dominantBaseline="middle" className={ui.tick}>
              {percent(v, digits)}
            </text>
          </g>
        ))}
        {xTicks.map((t) => (
          <text key={+t} x={x(t)} y={height - 8} textAnchor="middle" className={ui.tick}>
            {dateLabel(+t)}
          </text>
        ))}

        {/* break-even, a dashed reference line with its name */}
        <line x1={left} x2={right} y1={zeroY} y2={zeroY} className={ui.reference} />
        <text x={labels.zero.x} y={labels.zero.base} textAnchor={labels.zero.anchor} className={ui.halo}>
          Break-even 0%
        </text>

        <path d={wash} className={styles.wash} />
        <path d={path} className={styles.line} data-layer="total" />
        {openPath && <path d={openPath} className={styles.lineOpen} data-layer="open" />}
        {fallBand && fall && (
          <g aria-hidden="true">
            <circle cx={fallBand.x0} cy={y(points[fall.from]!.total)} r={3.5} className={styles.fallMark} />
            <circle cx={fallBand.x1} cy={y(points[fall.to]!.total)} r={3.5} className={styles.fallMark} />
          </g>
        )}
        <circle cx={x(end.t)} cy={y(end.total)} r={4} className={styles.dot} data-open={open || undefined} />
        <text x={x(end.t) - 8} y={labels.end} textAnchor="end" className={ui.halo}>
          {endText}
        </text>

        {p && (
          <>
            <line x1={x(p.t)} x2={x(p.t)} y1={top} y2={bottom} className={ui.cross} />
            <circle cx={x(p.t)} cy={y(p.total)} r={4} className={styles.dot} />
          </>
        )}
        <rect
          x={left}
          y={top}
          width={right - left}
          height={bottom - top}
          className={ui.overlay}
          tabIndex={0}
          aria-label="Running total. Use the left and right arrow keys to read each day."
          onPointerMove={onMove}
          onPointerDown={onMove}
          onPointerLeave={() => setHover(null)}
          onFocus={() => setHover(last)}
          onBlur={() => setHover(null)}
          onKeyDown={onKey}
        />
      </svg>
      {p && tip && <ChartTip x={x(p.t)} top={top} width={width} rows={tip} />}
    </>
  );
}
