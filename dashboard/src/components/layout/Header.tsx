import type { ReactNode } from "react";
import styles from "./Header.module.css";

export function Header({ badge, sample, children }: { badge: ReactNode; sample: boolean; children?: ReactNode }) {
  return (
    <header className={styles.hero}>
      <div className={styles.bar}>
        <span className={`label ${styles.tag}`}>BTC / hourly settlement</span>
        {badge}
      </div>
      <div className={styles.intro}>
        <h1 className={styles.title}>
          <span>My Bitcoin</span>
          <span>trading record</span>
        </h1>
        <p className={styles.lede}>
          An automated system that estimates where Bitcoin is likely to settle each hour, trades on that estimate,
          and keeps score.
        </p>
        {sample && (
          <p className={styles.sample} role="note">
            <span className="label">Sample data</span> For design only. Every number on this page is made up.
          </p>
        )}
      </div>
      {children && <div className={styles.readouts}>{children}</div>}
    </header>
  );
}
