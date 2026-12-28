import type { Forecast } from "../../data/schema.ts";
import { ago, countdown, money, timeET } from "../../lib/format.ts";
import { showsForecast, type Status } from "../../lib/status.ts";
import { Panel } from "../shared/Panel.tsx";
import styles from "../layout/Readout.module.css";

// The 5th, 25th, 75th and 95th percentiles among the 50 published quantiles.
const Q05 = 2, Q25 = 12, Q75 = 37, Q95 = 47;

type Props = { forecast?: Forecast; status: Status; now: number; loading?: boolean };

export function NextSettlement({ forecast, status, now, loading = false }: Props) {
  const q = forecast?.quantiles;
  const current = forecast && showsForecast(status);
  return (
    <Panel className={styles.readout} data-stale={!current}>
      <span className="label">Next settlement</span>
      {forecast && status !== "waiting" ? (
        <>
          <strong className={styles.value}>{timeET(forecast.settlesAt)}</strong>
          <span className={styles.change}>
            {status === "settling" ? "Settling now: the final minute's average decides it" : `in ${countdown(Date.parse(forecast.settlesAt) - now)}`}
          </span>
        </>
      ) : (
        <p className={styles.waiting}>{loading ? "Loading the forecast…" : "Waiting for the next hour’s forecast…"}</p>
      )}
      <small className={styles.note}>
        {loading
          ? "\u00a0"
          : current && q
          ? `Half of outcomes fall between ${money(q[Q25]!, 0)} and ${money(q[Q75]!, 0)}; 9 in 10 between ${money(q[Q05]!, 0)} and ${money(q[Q95]!, 0)}.`
          : status === "halted"
            ? "Trading is halted. The forecast is hidden until it resumes."
            : status === "off"
              ? "The system is offline. No forecast is being published."
              : status === "stale" && forecast
                ? `Forecast delayed. Last update ${ago(now - Date.parse(forecast.generatedAt))}.`
                : "A new forecast starts when the next hour opens."}
      </small>
    </Panel>
  );
}
