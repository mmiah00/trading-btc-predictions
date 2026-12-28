import type { ReactNode } from "react";
import styles from "./Placeholder.module.css";

type Props = { milestone: number; what: string; height?: number; children?: ReactNode };

// Marks where a later milestone draws something. `children` says what data
// is already loaded for it, so the placeholder doubles as a data check.
export function Placeholder({ milestone, what, height = 220, children }: Props) {
  return (
    <div className={styles.box} style={{ minHeight: height }}>
      <div className={styles.text}>
        <span className="label">Milestone {milestone}</span>
        <p className={styles.what}>{what}</p>
        {children && <div className={styles.data}>{children}</div>}
      </div>
    </div>
  );
}
