import type { Book } from "../../data/schema.ts";
import { cents, money } from "../../lib/format.ts";
import styles from "./Portfolio.module.css";

// The book's four headline numbers, as the daily report computed them.
export function StatRow({ summary: s }: { summary: Book["summary"] }) {
  const range = s.ci95Usd;
  const stats = [
    { label: "Net result after fees", value: money(s.netUsd, 2, true) },
    { label: "Hourly events traded", value: s.events.toLocaleString("en-US") },
    {
      label: "Average per event",
      value: s.meanPerEventUsd === null ? "None yet" : cents(s.meanPerEventUsd, true),
      notes: range
        ? [`95% range ${cents(range[0], true)} to ${cents(range[1], true)}`, range[0] <= 0 && range[1] >= 0 ? "Not yet clearly different from zero" : null]
        : ["Too few events for a range"],
    },
    { label: "Largest fall from a peak", value: money(s.maxDrawdownUsd), notes: ["Shaded on the chart"] },
  ];

  return (
    <dl className={styles.stats}>
      {stats.map((st) => (
        <div key={st.label} className={styles.stat}>
          <dt className="label">{st.label}</dt>
          <dd className={styles.value}>{st.value}</dd>
          {st.notes?.filter(Boolean).map((n) => (
            <dd key={n} className={styles.statNote}>{n}</dd>
          ))}
        </div>
      ))}
    </dl>
  );
}
