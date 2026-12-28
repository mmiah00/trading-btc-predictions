import { useId, type CSSProperties } from "react";
import { money } from "../../lib/format.ts";
import styles from "./MarketSection.module.css";

type Props = {
  level: number;
  min: number;
  max: number;
  step: number;
  chance: string | null;
  disabled: boolean;
  reason?: string;
  onChange: (level: number) => void;
};

export function LevelSlider({ level, min, max, step, chance, disabled, reason, onChange }: Props) {
  const id = useId();
  return (
    <div className={styles.slider}>
      <label htmlFor={id} className="label">Pick a price level</label>
      <input
        id={id}
        type="range"
        min={min}
        max={max}
        step={step}
        value={level}
        disabled={disabled}
        style={{ "--fill": `${((level - min) / (max - min || 1)) * 100}%` } as CSSProperties}
        aria-valuetext={chance ? `${money(level, 0)}, ${chance} chance of settling above` : money(level, 0)}
        onChange={(e) => onChange(Number(e.target.value))}
      />
      <p className={styles.chance} aria-live="polite">
        {disabled || !chance ? (
          reason ?? "No forecast to read right now."
        ) : (
          <>
            Chance of settling above <strong>{money(level, 0)}</strong>: <strong className={styles.big}>{chance}</strong>
          </>
        )}
      </p>
    </div>
  );
}
