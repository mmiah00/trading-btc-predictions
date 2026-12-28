import type { Signal } from "../../data/schema.ts";
import { money, timeET } from "../../lib/format.ts";

// A plain-words description, used for the tooltip, the screen-reader label
// and the table. Kalshi-derived numbers appear only when they were published.
export function describeSignal(s: Signal): { title: string; detail: string } {
  const side = s.side === "above" ? "above" : "below";
  const level = s.level !== undefined ? ` ${money(s.level, 0)}` : "";
  const settled = s.settlementValue !== undefined ? ` · settled at ${money(s.settlementValue)}` : "";
  return {
    title: `Bet ${side}${level}: ${s.won ? "won" : "lost"}`,
    detail: `${timeET(s.madeAt)} · model's chance ${Math.round(s.modelProbability * 100)}%${settled}`,
  };
}
