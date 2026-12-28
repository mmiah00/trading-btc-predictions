import { area, curveMonotoneX } from "d3-shape";
import type { Forecast } from "../../data/schema.ts";
import type { Layout } from "./layout.ts";
import styles from "./PriceChart.module.css";

type Band = Forecast["fan"][number];

// The model's 90% and 50% ranges from now to settlement: two light washes,
// no outlines.
export function ForecastFan({ fan, L, dim }: { fan: Forecast["fan"]; L: Layout; dim: boolean }) {
  if (fan.length < 2) return null;
  const x = (b: Band) => L.future(Date.parse(b.at));
  const outer = area<Band>().x(x).y0((b) => L.y(b.q05)).y1((b) => L.y(b.q95)).curve(curveMonotoneX)(fan);
  const inner = area<Band>().x(x).y0((b) => L.y(b.q25)).y1((b) => L.y(b.q75)).curve(curveMonotoneX)(fan);
  return (
    <g className={styles.fan} data-dim={dim} data-layer="fan">
      <path d={outer ?? ""} className={styles.fan90} />
      <path d={inner ?? ""} className={styles.fan50} />
    </g>
  );
}
