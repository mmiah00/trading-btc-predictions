import type { ReactNode } from "react";
import styles from "./Numbers.module.css";

// Every chart's numbers as plain tables, for screen readers and for anyone who
// would rather read than hover.
export function Numbers({ children }: { children: ReactNode }) {
  return (
    <details className={styles.details}>
      <summary>Show the numbers</summary>
      <div className={styles.tables}>{children}</div>
    </details>
  );
}
