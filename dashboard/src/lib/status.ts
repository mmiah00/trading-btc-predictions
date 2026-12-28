// What the page is allowed to claim about the forecast.
import type { Forecast } from "../data/schema.ts";
import { ago } from "./format.ts";
import { FORECAST_STALE_MS } from "./freshness.ts";

export type Status = "live" | "stale" | "halted" | "off" | "settling" | "waiting";

export const STALE_AFTER_MS = FORECAST_STALE_MS;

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

// The header badge: the forecast's status, or the connection's when that is
// the problem. "connecting" covers the moment before the first connection.
export type Badge = Status | "connecting" | "reconnecting" | "no-network";

export const badgeLabel: Record<Badge, string> = {
  ...statusLabel,
  connecting: "Connecting",
  reconnecting: "Reconnecting",
  "no-network": "No network",
};

// The badge's small print for a forecast status.
export function statusDetail(status: Status, f: Forecast | undefined, now: number): string | undefined {
  if (!f) return undefined;
  if (status === "live" || status === "settling") return `model v${f.modelVersion}`;
  if (status === "stale") return `last update ${ago(now - Date.parse(f.generatedAt))}`;
  return undefined;
}

// Connection failures in a row before the page says the feed is unavailable.
export const UNAVAILABLE_AFTER = 3;

type Connection = { phase: "connecting" | "open" | "reconnecting"; opened: boolean; failures: number };

export function liveBadge(c: Connection, online: boolean, f: Forecast | undefined, now: number): { status: Badge; detail?: string } {
  if (!online) return { status: "no-network", detail: "check your connection" };
  if (!c.opened)
    return { status: "connecting", detail: c.failures >= UNAVAILABLE_AFTER ? "feed unavailable, retrying" : undefined };
  if (c.phase !== "open")
    return { status: "reconnecting", detail: f ? `last update ${ago(now - Date.parse(f.generatedAt))}` : undefined };
  const status = deriveStatus(f, now, true);
  return { status, detail: statusDetail(status, f, now) };
}
