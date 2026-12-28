import { useMemo } from "react";
import { dotPositions, DOT_R, type Layout } from "./layout.ts";
import styles from "./PriceChart.module.css";

// The 50 outcomes as a dot plot at settlement. Dots above the chosen level
// are in the model color; the rest recede.
export function QuantileDots({ quantiles, L, level, dim }: { quantiles: readonly number[]; L: Layout; level: number | null; dim: boolean }) {
  const dots = useMemo(() => dotPositions(quantiles, L.y, L.settleX, L.right - L.settleX), [quantiles, L]);
  return (
    <g data-layer="dots" data-dim={dim} className={styles.dots}>
      {dots.map((d) => (
        <circle
          key={d.index}
          cx={d.x}
          cy={d.y}
          r={DOT_R}
          data-role="outcome"
          data-above={level === null || d.value > level}
          className={styles.dot}
        />
      ))}
    </g>
  );
}
