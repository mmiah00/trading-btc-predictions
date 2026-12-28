import type { Calibration } from "../../data/schema.ts";
import { ago, dayET, percent, timeET } from "../../lib/format.ts";
import { ChartFrame } from "../shared/ChartFrame.tsx";
import { Numbers } from "../shared/Numbers.tsx";
import { Panel } from "../shared/Panel.tsx";
import { describeBin, dotRadius, pct } from "./bins.ts";
import { CalibrationChart } from "./CalibrationChart.tsx";
import styles from "./Calibration.module.css";

// Rebuilt once a day after the New York day ends; past this age a run was missed.
const LATE_MS = 30 * 3_600_000;
const square = (w: number) => Math.round(Math.min(460, Math.max(280, w)));

// How often the fan's two ranges held, against what they promise.
function Coverage({ label, aim, held }: { label: string; aim: number; held: number | null }) {
  return (
    <div className={styles.coverRow}>
      <dt>{label}</dt>
      <dd>
        {held === null ? (
          "Not enough settled hours yet"
        ) : (
          <>
            <strong>{percent(held * 100)}</strong> of settlements landed inside · aim {pct(aim)}
          </>
        )}
      </dd>
      {held !== null && (
        <dd className={styles.track} aria-hidden="true">
          <span className={styles.fill} style={{ width: `${held * 100}%` }} />
          <span className={styles.aim} style={{ left: `${aim * 100}%` }} />
        </dd>
      )}
    </div>
  );
}

export function CalibrationSection({ calibration: c, error, now }: { calibration?: Calibration; error: Error | null; now: number }) {
  if (!c)
    return (
      <Panel>
        <p className={styles.status}>{error ? `Couldn't load the calibration: ${error.message}` : "Loading the calibration…"}</p>
      </Panel>
    );

  const age = now - Date.parse(c.generatedAt);
  const late = age > LATE_MS;
  const maxN = Math.max(1, ...c.bins.map((b) => b.n));
  const small = Math.min(...c.bins.map((b) => b.n)), big = maxN;

  return (
    <Panel className={styles.panel}>
      <p className={styles.caption} data-late={late || undefined}>
        {late ? (
          <>
            <strong>Update late.</strong> The last daily update ran {ago(age)}.
          </>
        ) : (
          <>Updated once a day · last {dayET(c.generatedAt)}, {timeET(c.generatedAt)}</>
        )}
      </p>

      {c.forecasts === 0 ? (
        <div className={styles.empty}>
          <p className={styles.emptyTitle}>No settled forecasts yet</p>
          <p>The chart appears once the first day of forecasts has settled and been scored.</p>
        </div>
      ) : (
        <>
          <div className={styles.layout}>
            <div className={styles.chart}>
              <ChartFrame height={square}>{({ width, height }) => <CalibrationChart width={width} height={height} bins={c.bins} />}</ChartFrame>
            </div>
            <div className={styles.aside}>
              <p>
                Each dot groups forecasts that gave a similar chance. Its bar is the range the true rate is likely in; a bar
                that crosses the diagonal is consistent with an honest model.
              </p>
              <div className={styles.sizes} aria-hidden="true">
                <svg width="64" height="28">
                  <circle cx="12" cy="14" r={dotRadius(small, maxN)} className={styles.dot} />
                  <circle cx="44" cy="14" r={dotRadius(big, maxN)} className={styles.dot} />
                </svg>
                <span>
                  Bigger dots hold more forecasts: {small.toLocaleString("en-US")} to {big.toLocaleString("en-US")}
                </span>
              </div>
              <div>
                <p className={styles.subhead}>Did the forecast ranges hold?</p>
                <dl className={styles.coverage}>
                  <Coverage label="The 50% range (the fan's darker band)" aim={0.5} held={c.coverage50} />
                  <Coverage label="The 90% range (the lighter band)" aim={0.9} held={c.coverage90} />
                </dl>
              </div>
              <p className={styles.small}>
                {c.forecasts.toLocaleString("en-US")} forecasts over {c.events.toLocaleString("en-US")} settled hours. Forecasts from
                the same hour move together, so this is less evidence than the count suggests; the ranges allow for that.
              </p>
            </div>
          </div>
          <Numbers>
            <table>
              <caption>Forecasts by the chance given</caption>
              <thead>
                <tr><th>Model said</th><th>Happened</th><th>95% range</th><th>Forecasts</th></tr>
              </thead>
              <tbody>
                {c.bins.map((b) => (
                  <tr key={b.forecast} aria-label={`${describeBin(b).title}. ${describeBin(b).detail}.`}>
                    <td>{pct(b.forecast)}</td>
                    <td>{percent(b.observed * 100)}</td>
                    <td>{pct(b.low)} to {pct(b.high)}</td>
                    <td>{b.n.toLocaleString("en-US")}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </Numbers>
        </>
      )}
    </Panel>
  );
}
