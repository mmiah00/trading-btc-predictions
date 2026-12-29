import { Panel } from "../shared/Panel.tsx";

const SOURCE = "https://github.com/mmiah00/trading-btc-predictions/tree/main";
import styles from "./HowItWorks.module.css";

const steps = [
  { name: "recorder", lang: "C++", what: "Collects Bitcoin prices and market data around the clock." },
  { name: "model", lang: "R", what: "Turns them into a range of outcomes for each hour's settlement." },
  { name: "engine", lang: "C++", what: "Trades only when the expected edge clears fees and a safety margin, within fixed risk limits." },
  { name: "dashboard", lang: "TypeScript", what: "Shows the record: this page. It has no connection to the engine." },
];

export function HowItWorks() {
  return (
    <Panel>
      <ol className={styles.steps}>
        {steps.map((s, i) => (
          <li key={s.name} className={styles.step}>
            <span className={styles.index}>{String(i + 1).padStart(2, "0")}</span>
            <span className={styles.name}>{s.name}</span>
            <span className={styles.lang}>{s.lang}</span>
            <span className={styles.what}>{s.what}</span>
          </li>
        ))}
      </ol>
      <p className={styles.note}>
        Settlement is the average of a reference index's 60 one-second prints before each hour. This page shows a
        market-wide price instead (the middle of three exchanges'), and centers the forecast on it, so it can differ
        slightly from the settlement.
      </p>
      <p className={styles.source}>
        <a href={SOURCE} target="_blank" rel="noopener noreferrer">
          <svg viewBox="0 0 16 16" width="18" height="18" aria-hidden="true">
            <path d="M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82.64-.18 1.32-.27 2-.27.68 0 1.36.09 2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8.013 8.013 0 0 0 16 8c0-4.42-3.58-8-8-8Z" />
          </svg>
          <span>Read the code on GitHub</span>
          <span aria-hidden="true">↗</span>
          <span className="visually-hidden">(opens in a new tab)</span>
        </a>
      </p>
    </Panel>
  );
}
