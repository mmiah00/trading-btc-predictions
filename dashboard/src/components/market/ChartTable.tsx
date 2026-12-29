import type { Forecast, Signal } from "../../data/schema.ts";
import { minuteET, money, timeET } from "../../lib/format.ts";
import { quantileAt } from "../../lib/probability.ts";
import { priceAt, type Point } from "../../lib/series.ts";
import { describeSignal } from "./describe.ts";
import { Numbers } from "../shared/Numbers.tsx";

const HALF_HOUR = 1_800_000;
const FIVE_MINUTES = 300_000;

// The price chart's numbers: the forecast's percentiles, the price every half
// hour, and the settled signals in range. Zoomed ("Next hour"), the price every
// five minutes and the forecast's ranges every ten.
export function ChartTable({ series, from, now, forecast, signals, zoom = false }: {
  series: Point[];
  from: number;
  now: number;
  forecast?: Forecast;
  signals: Signal[];
  zoom?: boolean;
}) {
  const q = forecast?.quantiles;
  const step = zoom ? FIVE_MINUTES : HALF_HOUR;
  // the fan has a band each minute from its start, then the settlement
  const bands = zoom && forecast ? forecast.fan.filter((_, i, all) => (i > 0 && i % 10 === 0) || i === all.length - 1) : [];
  const prices: [number, number][] = [];
  for (let t = Math.floor(now / step) * step; t >= from; t -= step) {
    const v = priceAt(series, t);
    if (v !== null) prices.push([t, v]);
  }
  const shown = signals.filter((s) => Date.parse(s.madeAt) >= from).toReversed();

  return (
    <Numbers>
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
      {bands.length > 0 && (
        <table data-wide>
          <caption>Forecast ranges by time (ET)</caption>
          <thead><tr><th>By</th><th>Half</th><th>9 in 10</th></tr></thead>
          <tbody>
            {bands.map((b) => (
              <tr key={b.at}><td>{minuteET(b.at)}</td><td>{money(b.q25, 0)}–{money(b.q75, 0)}</td><td>{money(b.q05, 0)}–{money(b.q95, 0)}</td></tr>
            ))}
          </tbody>
        </table>
      )}
      <table>
        <caption>Price every {zoom ? "5" : "30"} minutes</caption>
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
    </Numbers>
  );
}
