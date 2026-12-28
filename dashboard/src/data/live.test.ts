import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { emptyLive, reduce, replay } from "./live.ts";
import type { Envelope } from "./schema.ts";

const messages = JSON.parse(
  readFileSync(new URL("../../public/fixtures/normal/live.json", import.meta.url), "utf8"),
) as Envelope[];
const tick = messages.find((m) => m.type === "tick")!;

describe("replay", () => {
  it("keeps the latest of each message and every tick", () => {
    const s = replay(messages);
    expect(s.forecast?.spot).toBe(49881.37);
    expect(s.history?.points).toHaveLength(289);
    expect(s.signals?.signals.length).toBeGreaterThan(0);
    expect(s.ticks).toHaveLength(messages.filter((m) => m.type === "tick").length);
  });

  it("drops messages that fail the schema", () => {
    const s = replay([{ type: "tick", data: { price: 1 } }, { type: "quote", data: {} }, "junk", null]);
    expect(s).toEqual(emptyLive);
  });

  const tickAt = (ms: number): Envelope => ({ type: "tick", data: { ...tick.data, at: new Date(ms).toISOString() } } as Envelope);

  it("keeps at most 1,000 ticks", () => {
    let s = emptyLive;
    for (let i = 0; i < 1005; i++) s = reduce(s, tickAt(Date.parse("2026-12-27T15:00:00Z") + i * 10_000));
    expect(s.ticks).toHaveLength(1000);
  });

  it("drops a tick no newer than the last, as a reconnect replays them", () => {
    const t0 = Date.parse("2026-12-27T15:00:00Z");
    const s = [tickAt(t0), tickAt(t0 + 10_000), tickAt(t0 + 10_000), tickAt(t0 + 5_000)].reduce(reduce, emptyLive);
    expect(s.ticks.map((t) => Date.parse(t.at) - t0)).toEqual([0, 10_000]);
  });
});
