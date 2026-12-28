import { Panel } from "../shared/Panel.tsx";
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
        Settlement is the average of the 60 one-second index prints before each hour. The price at the top of the page is
        a market-wide price, so it can differ slightly from the center of the forecast.
      </p>
    </Panel>
  );
}
