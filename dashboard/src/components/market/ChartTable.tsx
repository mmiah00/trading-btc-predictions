import type { Forecast, Signal } from "../../data/schema.ts";
import { money, timeET } from "../../lib/format.ts";
import { quantileAt } from "../../lib/probability.ts";
import { priceAt, type Point } from "../../lib/series.ts";
import { describeSignal } from "./describe.ts";
import styles from "./MarketSection.module.css";

const HALF_HOUR = 1_800_000;

// The chart's numbers as plain tables, for screen readers and for anyone who
// would rather read than hover.
export function ChartTable({ series, from, now, forecast, signals }: {
  series: Point[];
  from: number;
  now: number;
  forecast?: Forecast;
  signals: Signal[];
}) {
  const q = forecast?.quantiles;
  const prices: [number, number][] = [];
  for (let t = Math.floor(now / HALF_HOUR) * HALF_HOUR; t >= from; t -= HALF_HOUR) {
    const v = priceAt(series, t);
    if (v !== null) prices.push([t, v]);
  }
  const shown = signals.filter((s) => Date.parse(s.madeAt) >= from).toReversed();

  return (
    <details className={styles.details}>
      <summary>Show the numbers</summary>
      <div className={styles.tables}>
        {q && forecast && (
          <table>
            <caption>Forecast for {timeET(forecast.settlesAt)}</caption>
            <thead><tr><th>Chance below</th><th>Price</th></tr></thead>
            <tbody>
              {[0.05, 0.25, 0.5, 0.75, 0.95].map((p) => (
                <tr key={p}><td>{Math.round(p * 100)}%</td><td>{money(quantileAt(p, q), 0)}</td></tr>
              ))}
            </tbody>
          </table>
        )}
        <table>
          <caption>Price every 30 minutes</caption>
          <thead><tr><th>Time</th><th>Price</th></tr></thead>
          <tbody>
            {prices.map(([t, v]) => <tr key={t}><td>{timeET(t)}</td><td>{money(v, 0)}</td></tr>)}
          </tbody>
        </table>
        <table>
          <caption>Settled signals</caption>
          <thead><tr><th>Signal</th><th>Details</th></tr></thead>
          <tbody>
            {shown.length === 0 && <tr><td colSpan={2}>None in this range.</td></tr>}
            {shown.map((s, i) => {
              const d = describeSignal(s);
              return <tr key={`${s.madeAt}#${i}`}><td>{d.title}</td><td>{d.detail}</td></tr>;
            })}
          </tbody>
        </table>
      </div>
    </details>
  );
}
