import type { Tick } from "../../data/schema.ts";
import { ago, money, percent } from "../../lib/format.ts";
import { PRICE_DELAYED_MS } from "../../lib/freshness.ts";
import { Panel } from "../shared/Panel.tsx";
import styles from "./Readout.module.css";

// The middle of three exchanges' prices (Kraken, Gemini, Bitstamp): the same
// price the forecast is centered on. Contracts settle on a separate index that
// isn't shown here, which can differ from it by a few dollars.
export function CurrentPrice({ tick, now, sample }: { tick?: Tick; now: number; sample: boolean }) {
  if (!tick)
    return (
      <Panel className={styles.readout}>
        <span className="label">Bitcoin now</span>
        <p className={styles.waiting}>Waiting for the Bitcoin price…</p>
      </Panel>
    );
  const age = now - Date.parse(tick.at);
  const delayed = age > PRICE_DELAYED_MS;
  const change = tick.change24hPct;
  return (
    <Panel className={styles.readout} data-stale={delayed}>
      <span className="label">Bitcoin now</span>
      <strong className={styles.value}>{money(tick.price)}</strong>
      {change !== null && (
        <span className={styles.change} data-dir={change >= 0 ? "up" : "down"}>
          {change >= 0 ? "Up" : "Down"} {percent(Math.abs(change), 2)} in 24 hours
        </span>
      )}
      <small className={styles.note}>
        {delayed ? "Price delayed. " : ""}Updated {ago(age)}.{" "}
        {sample ? "Sample price, made up for design." : "Middle of Kraken, Gemini and Bitstamp prices."}
      </small>
    </Panel>
  );
}
