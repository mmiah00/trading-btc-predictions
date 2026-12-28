// What the page is allowed to claim about the forecast.
import type { Forecast } from "../data/schema.ts";

export type Status = "live" | "stale" | "halted" | "off" | "settling" | "waiting";

export const STALE_AFTER_MS = 5_000;

export function deriveStatus(f: Forecast | undefined, now: number, connected = true): Status {
  if (!f) return connected ? "waiting" : "stale";
  if (f.engineStatus === "halted" || f.engineStatus === "off") return f.engineStatus;
  if (now >= Date.parse(f.settlesAt)) return "waiting";
  if (!connected || now - Date.parse(f.generatedAt) > STALE_AFTER_MS) return "stale";
  return f.engineStatus === "settling" ? "settling" : "live";
}

// Whether the forecast fan and dots may be drawn as current.
export const showsForecast = (s: Status) => s === "live" || s === "settling";

export const statusLabel: Record<Status, string> = {
  live: "Live",
  settling: "Settling",
  stale: "Delayed",
  halted: "Trading halted",
  off: "Offline",
  waiting: "Waiting for the next hour",
};
