import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import type { Envelope, Forecast } from "../data/schema.ts";
import { deriveStatus, type Status } from "./status.ts";

const root = new URL("../../public/fixtures/", import.meta.url);
const index = JSON.parse(readFileSync(new URL("index.json", root), "utf8")) as { name: string; now: string }[];
const forecastOf = (name: string) =>
  (JSON.parse(readFileSync(new URL(`${name}/live.json`, root), "utf8")) as Envelope[])
    .find((m): m is Extract<Envelope, { type: "forecast" }> => m.type === "forecast")!.data;

const expected: Record<string, Status> = {
  normal: "live", settling: "settling", waiting: "waiting", stale: "stale", halted: "halted", off: "off",
  "no-trades": "live", "losing-streak": "live", restricted: "live", "report-late": "live", "fresh-start": "live",
};

describe("deriveStatus", () => {
  it.each(index.map((s) => [s.name, s.now] as const))("%s fixture shows its state", (name, now) => {
    expect(deriveStatus(forecastOf(name), Date.parse(now))).toBe(expected[name]);
  });

  const f: Forecast = forecastOf("normal");
  const made = Date.parse(f.generatedAt);

  it("goes stale 5 seconds after the last forecast", () => {
    expect(deriveStatus(f, made + 5_000)).toBe("live");
    expect(deriveStatus(f, made + 5_001)).toBe("stale");
  });

  it("treats a dropped connection as stale", () => {
    expect(deriveStatus(f, made, false)).toBe("stale");
    expect(deriveStatus(undefined, made, false)).toBe("stale");
  });

  it("waits once the hour has settled, and before any forecast arrives", () => {
    expect(deriveStatus(f, Date.parse(f.settlesAt))).toBe("waiting");
    expect(deriveStatus(undefined, made)).toBe("waiting");
  });

  it("puts halted and off ahead of everything else", () => {
    const late = Date.parse(f.settlesAt) + 60_000;
    expect(deriveStatus({ ...f, engineStatus: "halted" }, late, false)).toBe("halted");
    expect(deriveStatus({ ...f, engineStatus: "off" }, late)).toBe("off");
  });
});
