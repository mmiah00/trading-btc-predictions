import type { Signal } from "../../data/schema.ts";
import { describeSignal } from "./describe.ts";
import styles from "./PriceChart.module.css";

export type Placed = { signal: Signal; x: number; y: number; key: string };

// ▲ bet above, ▼ bet below; filled = won, hollow = lost. Shape and fill carry
// the meaning, so the green and red are never the only cue.
export function SignalMarkers({ placed, active, onActivate }: { placed: Placed[]; active: string | null; onActivate: (key: string | null) => void }) {
  return (
    <g data-layer="signals">
      {placed.map(({ signal: s, x, y, key }) => {
        const d = s.side === "above" ? `M${x} ${y - 7}l6.5 11h-13z` : `M${x} ${y + 7}l6.5-11h-13z`;
        const { title, detail } = describeSignal(s);
        return (
          <g
            key={key}
            tabIndex={0}
            role="img"
            aria-label={`${title}. ${detail}.`}
            data-role="signal"
            data-won={s.won}
            className={styles.signal}
            onPointerEnter={() => onActivate(key)}
            onPointerLeave={() => onActivate(null)}
            onFocus={() => onActivate(key)}
            onBlur={() => onActivate(null)}
          >
            <circle cx={x} cy={y} r={13} className={styles.hit} />
            {active === key && <circle cx={x} cy={y} r={11} className={styles.focusRing} />}
            <path d={d} className={styles.mark} />
          </g>
        );
      })}
    </g>
  );
}
