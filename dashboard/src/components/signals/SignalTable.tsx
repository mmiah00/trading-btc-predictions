import type { Signal } from "../../data/schema.ts";
import { nyDate } from "../../data/schema.ts";
import { dayET, money, timeET } from "../../lib/format.ts";
import { Panel } from "../shared/Panel.tsx";
import styles from "./Signals.module.css";

const MIN = 60_000;

// ▲ above, ▼ below, as on the price chart.
function Side({ side }: { side: Signal["side"] }) {
  return (
    <svg width="11" height="10" viewBox="0 0 11 10" aria-hidden="true" className={styles.side}>
      <path d={side === "above" ? "M5.5 0.5l5 9h-10z" : "M5.5 9.5l5-9h-10z"} />
    </svg>
  );
}

// Filled won, hollow lost, always with the word.
function Result({ won }: { won: boolean }) {
  return (
    <span className={styles.result} data-won={won}>
      <svg width="10" height="10" aria-hidden="true">
        <circle cx="5" cy="5" r="4" />
      </svg>
      {won ? "Won" : "Lost"}
    </span>
  );
}

// The settled signals from the last 24 hours, newest first. Strike levels and
// settlement values appear only when the publisher included them.
export function SignalTable({ signals, loading, error, now }: { signals?: Signal[]; loading: boolean; error: Error | null; now: number }) {
  if (!signals)
    return (
      <Panel>
        <p className={styles.status}>{error ? `Couldn't load the signals: ${error.message}` : loading ? "Loading the signals…" : "No signals yet."}</p>
      </Panel>
    );

  if (signals.length === 0)
    return (
      <Panel>
        <div className={styles.empty}>
          <p className={styles.emptyTitle}>No settled signals in the last 24 hours</p>
          <p>A signal is listed here once its hour has settled.</p>
        </div>
      </Panel>
    );

  const rows = signals.toReversed();
  const won = signals.filter((s) => s.won).length;
  const expected = signals.reduce((n, s) => n + s.modelProbability, 0);
  const levels = signals.some((s) => s.level !== undefined);
  const values = signals.some((s) => s.settlementValue !== undefined);
  const today = nyDate(new Date(now).toISOString());
  const hour = (t: string) => (nyDate(t) === today ? timeET(t) : `${dayET(t)}, ${timeET(t)}`);
  const bet = (s: Signal) => `${s.side === "above" ? "Above" : "Below"}${s.level !== undefined ? ` ${money(s.level, 0)}` : ""}`;
  const placed = (s: Signal) => `${Math.round((Date.parse(s.settledAt) - Date.parse(s.madeAt)) / MIN)} min before`;
  const chance = (s: Signal) => `${Math.round(s.modelProbability * 100)}%`;

  return (
    <Panel className={styles.panel}>
      <p className={styles.summary}>
        <strong>{signals.length}</strong> signals settled in the last 24 hours. <strong>{won}</strong> won; the model expected
        about <strong>{Math.round(expected)}</strong>.
        {!levels && <span className={styles.withheld}> Strike levels and settlement values are withheld.</span>}
      </p>
      {/* a table on wide screens, a list of cards on phones (only one is ever displayed) */}
      <div className={styles.scroll} tabIndex={0} role="region" aria-label="Settled signals, newest first">
        <table className={styles.table}>
          <thead>
            <tr>
              <th scope="col">Hour</th>
              <th scope="col">Bet</th>
              <th scope="col">Placed</th>
              <th scope="col" className={styles.num}>Model’s chance</th>
              {values && <th scope="col" className={styles.num}>Settled at</th>}
              <th scope="col">Result</th>
            </tr>
          </thead>
          <tbody>
            {rows.map((s, i) => (
              <tr key={`${s.madeAt}#${i}`}>
                <td>{hour(s.settledAt)}</td>
                <td>
                  <Side side={s.side} /> {bet(s)}
                </td>
                <td>{placed(s)}</td>
                <td className={styles.num}>{chance(s)}</td>
                {values && <td className={styles.num}>{s.settlementValue === undefined ? "—" : money(s.settlementValue)}</td>}
                <td><Result won={s.won} /></td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>
      <ol className={styles.cards} aria-label="Settled signals, newest first">
        {rows.map((s, i) => (
          <li key={`${s.madeAt}#${i}`} className={styles.card}>
            <div className={styles.cardTop}>
              <span>{hour(s.settledAt)}</span>
              <Result won={s.won} />
            </div>
            <p className={styles.cardBet}>
              <Side side={s.side} /> {bet(s)}
            </p>
            <p className={styles.cardMeta}>
              Model’s chance {chance(s)} · placed {placed(s)}
              {s.settlementValue !== undefined && ` · settled at ${money(s.settlementValue)}`}
            </p>
          </li>
        ))}
      </ol>
    </Panel>
  );
}
