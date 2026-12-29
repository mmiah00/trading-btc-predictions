import { useMemo, useState } from "react";
import type { Live } from "../../data/live.ts";
import { ago, countdown, timeET } from "../../lib/format.ts";
import { chanceText, probAbove } from "../../lib/probability.ts";
import { priceSeries } from "../../lib/series.ts";
import type { Status } from "../../lib/status.ts";
import { ChartFrame } from "../shared/ChartFrame.tsx";
import { Panel } from "../shared/Panel.tsx";
import { Segmented } from "../shared/Segmented.tsx";
import { ChartTable } from "./ChartTable.tsx";
import { chartHeight, zoomHeight } from "./layout.ts";
import { defaultLevel, sliderRange } from "./level.ts";
import { LevelSlider } from "./LevelSlider.tsx";
import { PriceChart, type ForecastMode } from "./PriceChart.tsx";
import styles from "./MarketSection.module.css";

// "Next hour" zooms in: half an hour of history, the forecast across most of
// the width, and a finer price scale. The others show hours of history.
type View = "next" | 3 | 12 | 24;
const VIEWS: readonly { value: View; label: string }[] = [
  { value: "next", label: "Next hour" },
  { value: 3, label: "3 hours" },
  { value: 12, label: "12 hours" },
  { value: 24, label: "24 hours" },
];
const HOUR = 3_600_000;

function words(status: Status, f: Live["forecast"], now: number) {
  const age = f ? ago(now - Date.parse(f.generatedAt)) : "";
  switch (status) {
    case "live": return { caption: f ? `Forecast for ${timeET(f.settlesAt)} · ${countdown(Date.parse(f.settlesAt) - now)} left` : "", note: "" };
    case "settling": return { caption: f ? `Settling now: the average of the final minute decides ${timeET(f.settlesAt)}` : "", note: "" };
    case "stale": return { caption: `Forecast delayed · last update ${age}`, note: `Delayed. The last forecast arrived ${age}.` };
    case "halted": return { caption: "Trading is halted", note: "Trading is halted. The forecast is hidden until it resumes." };
    case "off": return { caption: "Offline", note: "The system is offline. No forecast is being published." };
    case "waiting": return { caption: "The hour has settled", note: "Waiting for the next hour’s forecast." };
  }
}

export function MarketSection({ live, now, status }: { live?: Live; now: number; status: Status }) {
  const [view, setView] = useState<View>(12);
  const zoom = view === "next";
  const hours = zoom ? 0.5 : view;
  const [picked, setPicked] = useState<number | null>(null);
  const f = live?.forecast;
  const q = f?.quantiles ?? null;
  const series = useMemo(() => priceSeries(live?.history, live?.ticks ?? []), [live?.history, live?.ticks]);
  const signals = live?.signals?.signals ?? [];

  const mode: ForecastMode = !q ? "hidden" : status === "live" || status === "settling" ? "live" : status === "stale" ? "grey" : "hidden";
  const { caption, note } = words(status, f, now);
  const range = useMemo(() => (q ? sliderRange(q) : null), [q]);
  const level = range && q ? Math.min(range.max, Math.max(range.min, picked ?? defaultLevel(q, range.step))) : null;
  const chance = q && level !== null && mode === "live" ? chanceText(probAbove(level, q)) : null;

  return (
    <Panel className={styles.panel}>
      <div className={styles.controls}>
        <Segmented label="Chart view" options={VIEWS} value={view} onChange={setView} />
        <p className={styles.caption} data-status={status}>{caption}</p>
      </div>

      <ul className={styles.legend} aria-label="Legend">
        <li><svg width="22" height="10" aria-hidden="true"><line x1="1" x2="21" y1="5" y2="5" className={styles.keyPrice} /></svg>Bitcoin price</li>
        <li><svg width="14" height="12" aria-hidden="true"><rect width="14" height="12" rx="3" className={styles.key50} /></svg>Half of outcomes</li>
        <li><svg width="14" height="12" aria-hidden="true"><rect width="14" height="12" rx="3" className={styles.key90} /></svg>9 in 10</li>
        <li><svg width="10" height="10" aria-hidden="true"><circle cx="5" cy="5" r="4" className={styles.keyDot} /></svg>1-in-50 outcome above your level</li>
        <li><svg width="28" height="14" aria-hidden="true"><path d="M7 1.5l5.5 10h-11z" className={styles.keyWon} /><path d="M21 12.5l5.5-10h-11z" className={styles.keyLost} /></svg>Bet above / below: filled won, hollow lost</li>
      </ul>

      <ChartFrame height={zoom ? zoomHeight : chartHeight}>
        {({ width, height }) => (
          <PriceChart
            width={width}
            height={height}
            now={now}
            hours={hours}
            zoom={zoom}
            series={series}
            forecast={f}
            mode={mode}
            note={note}
            signals={signals}
            level={level}
            levelRange={range ? [range.min, range.max] : null}
            chance={chance}
          />
        )}
      </ChartFrame>

      {/* no slider when no forecast is drawn: there would be nothing to read */}
      {range && level !== null && mode !== "hidden" ? (
        <LevelSlider
          level={level}
          min={range.min}
          max={range.max}
          step={range.step}
          chance={chance}
          disabled={mode !== "live"}
          reason={note || undefined}
          onChange={setPicked}
        />
      ) : (
        <p className={styles.chance}>{note || "No forecast to read right now."}</p>
      )}

      <ChartTable series={series} from={now - hours * HOUR} now={now} forecast={mode === "hidden" ? undefined : f} signals={signals} zoom={zoom} />
    </Panel>
  );
}
