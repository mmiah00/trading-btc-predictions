import { useMemo, useState } from "react";
import { dayOpen, nyDate, type Portfolio } from "../../data/schema.ts";
import { ago, dateLabel, dayET, percent, timeET } from "../../lib/format.ts";
import { PORTFOLIO_LATE_MS } from "../../lib/freshness.ts";
import { ChartFrame } from "../shared/ChartFrame.tsx";
import { Numbers } from "../shared/Numbers.tsx";
import { Panel } from "../shared/Panel.tsx";
import { Segmented } from "../shared/Segmented.tsx";
import { PnlChart } from "./PnlChart.tsx";
import { cumulative, largestFall, pnlHeight } from "./pnl.ts";
import { StatRow } from "./StatRow.tsx";
import styles from "./Portfolio.module.css";

type Which = "live" | "paper";

const BOOKS = [
  { value: "live", label: "Live trading" },
  { value: "paper", label: "Paper trading" },
] as const;

const about: Record<Which, string> = {
  live: "Real money, after fees, as a percentage of the bankroll.",
  paper: "The same signals, traded on paper after the same fees, as a percentage of the bankroll. No money at risk.",
};

// The standard notice for simulated results, shown with the paper record.
const HYPOTHETICAL =
  "These results are based on simulated or hypothetical performance results that have certain inherent limitations. Unlike the results shown in an actual performance record, these results do not represent actual trading. Also, because these trades have not actually been executed, these results may have under-or over-compensated for the impact, if any, of certain market factors, such as lack of liquidity. Simulated or hypothetical trading programs in general are also subject to the fact that they are designed with the benefit of hindsight. No representation is being made that any account will or is likely to achieve profits or losses similar to these being shown.";

export function PortfolioSection({ portfolio, error, now }: { portfolio?: Portfolio; error: Error | null; now: number }) {
  const [which, setWhich] = useState<Which>("live");
  const book = portfolio?.[which];
  const lastDay = book?.days.at(-1)?.date;
  const open = portfolio && lastDay && dayOpen(portfolio, lastDay) ? lastDay : undefined;
  const points = useMemo(() => cumulative(book?.days ?? [], open), [book, open]);
  const fall = useMemo(() => largestFall(points), [points]);

  if (!portfolio || !book)
    return (
      <Panel>
        <p className={styles.status}>{error ? `Couldn't load the record: ${error.message}` : "Loading the record…"}</p>
      </Panel>
    );

  const through = portfolio.settledThrough;
  const settlement = nyDate(through) === nyDate(new Date(now).toISOString()) ? timeET(through) : `${dayET(through)}, ${timeET(through)}`;
  const age = now - Date.parse(portfolio.generatedAt);
  const late = age > PORTFOLIO_LATE_MS;
  const empty = book.summary.events === 0;
  const first = points[1], last = points.at(-1);
  const span = first && last ? `${dateLabel(first.t)} to ${dateLabel(last.t)}${last.open ? " (so far)" : ""}` : "";

  return (
    <Panel className={styles.panel}>
      <div className={styles.head}>
        <Segmented label="Record shown" options={BOOKS} value={which} onChange={setWhich} />
        <p className={styles.caption} data-late={late || undefined}>
          {late ? (
            <>
              <strong>Update late.</strong> The last one ran {ago(age)}, through the {settlement} settlement.
            </>
          ) : (
            <>Updated after every hourly settlement · through {settlement}</>
          )}
        </p>
      </div>
      <p className={styles.about}>{about[which]}</p>

      {which === "paper" && (
        <p className={styles.notice}>
          <span className="label">Hypothetical results</span> {HYPOTHETICAL}
        </p>
      )}

      {empty ? (
        <div className={styles.empty}>
          <p className={styles.emptyTitle}>No {which} trades yet</p>
          {which === "live" ? (
            <>
              <p>Real-money trading hasn’t started. The paper record shows how the system does with no money at risk.</p>
              <button type="button" className={styles.switch} onClick={() => setWhich("paper")}>
                See paper trading
              </button>
            </>
          ) : (
            <p>Paper results appear here after the first full day.</p>
          )}
        </div>
      ) : (
        <>
          <StatRow summary={book.summary} />
          <div>
            <p className={styles.chartTitle}>
              Running total after fees <span>· {book.days.length} days, {span}</span>
            </p>
            <ChartFrame height={pnlHeight}>
              {({ width, height }) => (
                <PnlChart
                  width={width}
                  height={height}
                  points={points}
                  fall={fall}
                  fallPct={book.summary.maxDrawdownPct}
                  label={`Running total of ${which} results after fees, in percent of the bankroll, by day, ${span}. It ends at ${percent(book.summary.netPct, 2, true)}.`}
                />
              )}
            </ChartFrame>
          </div>
          <Numbers>
            <div className={styles.scroll}>
              <table>
                <caption>Each day, newest first</caption>
                <thead>
                  <tr><th>Day</th><th>Events</th><th>That day</th><th>Running total</th></tr>
                </thead>
                <tbody>
                  {points.slice(1).toReversed().map((p) => (
                    <tr key={p.t}>
                      <td>{dateLabel(p.t)}{p.open ? " (so far)" : ""}</td>
                      <td>{p.events}</td>
                      <td>{percent(p.netPct, 2, true)}</td>
                      <td>{percent(p.total, 2, true)}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </Numbers>
        </>
      )}
    </Panel>
  );
}
