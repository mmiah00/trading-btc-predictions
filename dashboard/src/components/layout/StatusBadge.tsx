import { badgeLabel, type Badge } from "../../lib/status.ts";
import styles from "./StatusBadge.module.css";

export function StatusBadge({ status, detail }: { status: Badge; detail?: string }) {
  return (
    <span className={styles.badge} data-status={status} role="status">
      <span className={styles.dot} aria-hidden="true" />
      <span>{badgeLabel[status]}</span>
      {detail && <span className={styles.detail}>{detail}</span>}
    </span>
  );
}
