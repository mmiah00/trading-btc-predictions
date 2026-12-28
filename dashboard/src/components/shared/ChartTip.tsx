import ui from "./Chart.module.css";

export type TipRow = { value: string; label: string };

// The hover and keyboard readout. It sits beside the crosshair, flipping to the
// left near the right edge, and is announced politely to screen readers.
export function ChartTip({ x, top, width, rows }: { x: number; top: number; width: number; rows: TipRow[] }) {
  return (
    <div
      className={ui.tip}
      role="status"
      style={{ left: x, top, transform: x > width - 250 ? "translateX(calc(-100% - 14px))" : "translateX(14px)" }}
    >
      {rows.map((r, i) => (
        <div key={i} className={ui.tipRow}>
          <strong>{r.value}</strong>
          <span>{r.label}</span>
        </div>
      ))}
    </div>
  );
}
