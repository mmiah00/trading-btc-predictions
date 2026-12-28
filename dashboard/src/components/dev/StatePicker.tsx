import type { SampleState } from "../../data/useSample.ts";
import styles from "./StatePicker.module.css";

// Switches between the sample page states while the site runs on sample data.
export function StatePicker({ states, value, onChange }: { states: SampleState[]; value: string; onChange: (name: string) => void }) {
  const current = states.find((s) => s.name === value);
  return (
    <div className={styles.picker}>
      <label className={styles.row}>
        <span className="label">Sample state</span>
        <select value={value} onChange={(e) => onChange(e.target.value)} className={styles.select}>
          {states.map((s) => (
            <option key={s.name} value={s.name}>{s.label}</option>
          ))}
        </select>
      </label>
      {current && <span className={styles.note}>{current.note}</span>}
    </div>
  );
}
