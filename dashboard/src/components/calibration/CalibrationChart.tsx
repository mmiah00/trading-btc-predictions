import { scaleLinear } from "d3-scale";
import { useState } from "react";
import { ChartTip } from "../shared/ChartTip.tsx";
import ui from "../shared/Chart.module.css";
import { describeBin, dotRadius, pct, TICKS, type Bin } from "./bins.ts";
import styles from "./Calibration.module.css";

// Model said (across) against how often it happened (up). An honest model's
// dots sit on the diagonal; each bar is the range the true rate could be in.
export function CalibrationChart({ width, height, bins }: { width: number; height: number; bins: Bin[] }) {
  const [active, setActive] = useState<number | null>(null);
  const top = 26, bottom = 40, left = 46, right = 14;
  const side = Math.max(120, Math.min(width - left - right, height - top - bottom));
  const x0 = left + Math.max(0, (width - left - right - side) / 2);
  const x = scaleLinear().domain([0, 1]).range([x0, x0 + side]);
  const y = scaleLinear().domain([0, 1]).range([top + side, top]);
  const maxN = Math.max(...bins.map((b) => b.n));
  const b = active === null ? null : bins[active]!;
  const tip = b && describeBin(b);

  return (
    <>
      <svg width={width} height={height} className={ui.svg} role="group" aria-label="Calibration: how often each forecast came true">
        {TICKS.map((v) => (
          <g key={v}>
            <line x1={x(0)} x2={x(1)} y1={y(v)} y2={y(v)} className={ui.grid} />
            <line x1={x(v)} x2={x(v)} y1={y(0)} y2={y(1)} className={ui.grid} />
            <text x={x(0) - 8} y={y(v)} textAnchor="end" dominantBaseline="middle" className={ui.tick}>{pct(v)}</text>
            <text x={x(v)} y={y(0) + 16} textAnchor="middle" className={ui.tick}>{pct(v)}</text>
          </g>
        ))}
        <text x={x(0.5)} y={y(0) + 34} textAnchor="middle" className={styles.axisName}>Model’s chance</text>
        <text x={x(0)} y={top - 12} className={styles.axisName}>How often it happened</text>

        {/* the diagonal: said = happened. Named in the top-left corner, which an
            honest model leaves empty; the line's far end is crowded with dots. */}
        <line x1={x(0)} y1={y(0)} x2={x(1)} y2={y(1)} className={ui.reference} />
        <line x1={x(0) + 10} x2={x(0) + 30} y1={y(1) + 16} y2={y(1) + 16} className={ui.reference} />
        <text x={x(0) + 36} y={y(1) + 16} dominantBaseline="middle" className={ui.halo}>Honest: said = happened</text>

        {bins.map((bin, i) => {
          const cx = x(bin.forecast), cy = y(bin.observed), r = dotRadius(bin.n, maxN);
          const d = describeBin(bin);
          return (
            <g
              key={i}
              tabIndex={0}
              role="img"
              aria-label={`${d.title}. ${d.detail}.`}
              data-role="bin"
              className={styles.bin}
              onPointerEnter={() => setActive(i)}
              onPointerLeave={() => setActive(null)}
              onFocus={() => setActive(i)}
              onBlur={() => setActive(null)}
            >
              <line x1={cx} x2={cx} y1={y(bin.low)} y2={y(bin.high)} className={styles.range} />
              <line x1={cx - 4} x2={cx + 4} y1={y(bin.low)} y2={y(bin.low)} className={styles.range} />
              <line x1={cx - 4} x2={cx + 4} y1={y(bin.high)} y2={y(bin.high)} className={styles.range} />
              <circle cx={cx} cy={cy} r={Math.max(r, 12)} className={styles.hit} />
              {active === i && <circle cx={cx} cy={cy} r={r + 4} className={styles.focusRing} />}
              <circle cx={cx} cy={cy} r={r} className={styles.dot} />
            </g>
          );
        })}
      </svg>
      {b && tip && <ChartTip x={x(b.forecast)} top={top} width={width} rows={[{ value: tip.title, label: tip.detail }]} />}
    </>
  );
}
