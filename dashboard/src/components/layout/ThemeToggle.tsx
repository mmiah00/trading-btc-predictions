import type { ReactNode } from "react";
import type { Theme } from "../../lib/theme.ts";
import styles from "./ThemeToggle.module.css";

const icons: Record<Theme, ReactNode> = {
  light: (
    <>
      <circle cx="12" cy="12" r="4.2" />
      <path d="M12 2.5v2.2M12 19.3v2.2M2.5 12h2.2M19.3 12h2.2M5.3 5.3l1.6 1.6M17.1 17.1l1.6 1.6M5.3 18.7l1.6-1.6M17.1 6.9l1.6-1.6" />
    </>
  ),
  dark: <path d="M20 14.6A8.2 8.2 0 0 1 9.4 4a8.2 8.2 0 1 0 10.6 10.6Z" />,
};

const names: Record<Theme, string> = { light: "Light", dark: "Dark" };

// Two pressed-state buttons, so the current theme is always visible and spoken.
export function ThemeToggle({ theme, onChange }: { theme: Theme; onChange: (t: Theme) => void }) {
  return (
    <div role="group" aria-label="Theme" className={styles.switch}>
      {(["light", "dark"] as const).map((t) => (
        <button key={t} type="button" aria-pressed={theme === t} aria-label={names[t]} title={`${names[t]} theme`} onClick={() => onChange(t)}>
          <svg viewBox="0 0 24 24" width="17" height="17" aria-hidden="true">
            {icons[t]}
          </svg>
        </button>
      ))}
    </div>
  );
}
