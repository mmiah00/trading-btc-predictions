import type { Book } from "../../data/schema.ts";
import { percent } from "../../lib/format.ts";
import styles from "./Portfolio.module.css";

// The book's four headline numbers, as the daily report computed them, in
// percent of the bankroll.
export function StatRow({ summary: s }: { summary: Book["summary"] }) {
  const range = s.ci95Pct;
  const stats = [
    { label: "Net result after fees", value: percent(s.netPct, 2, true), notes: ["Of the bankroll"] },
    { label: "Hourly events traded", value: s.events.toLocaleString("en-US") },
    {
      label: "Average per event",
      value: s.meanPerEventPct === null ? "None yet" : percent(s.meanPerEventPct, 2, true),
      notes: range
        ? [`95% range ${percent(range[0], 2, true)} to ${percent(range[1], 2, true)}`, range[0] <= 0 && range[1] >= 0 ? "Not yet clearly different from zero" : null]
        : ["Too few events for a range"],
    },
    { label: "Largest fall from a peak", value: percent(s.maxDrawdownPct, 2), notes: ["Shaded on the chart"] },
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
