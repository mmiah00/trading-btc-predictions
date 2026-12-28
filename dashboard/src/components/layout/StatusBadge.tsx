import { statusLabel, type Status } from "../../lib/status.ts";
import styles from "./StatusBadge.module.css";

// "connecting" covers the moment before the first message arrives.
export function StatusBadge({ status, detail }: { status: Status | "connecting"; detail?: string }) {
  return (
    <span className={styles.badge} data-status={status} role="status">
      <span className={styles.dot} aria-hidden="true" />
      <span>{status === "connecting" ? "Connecting" : statusLabel[status]}</span>
      {detail && <span className={styles.detail}>{detail}</span>}
    </span>
  );
}
