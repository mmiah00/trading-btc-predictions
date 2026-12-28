import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { ViewerMessage, type Envelope } from "../src/data/schema.ts";
import { accept, addTick, clockMessage, MAX_MESSAGE_BYTES, MAX_TICKS, redact } from "./relay.ts";

const messages = JSON.parse(
  readFileSync(new URL("../public/fixtures/normal/live.json", import.meta.url), "utf8"),
) as Envelope[];
const of = <T extends Envelope["type"]>(type: T) => messages.find((m) => m.type === type) as Extract<Envelope, { type: T }>;

describe("accept", () => {
  it("passes every message of the normal sample", () => {
    for (const m of messages) expect(accept(JSON.stringify(m), true)).toMatchObject({ ok: true, type: m.type });
  });

  it("re-serializes the checked copy", () => {
    const raw = `{ "type": "tick",\n  "data": ${JSON.stringify(of("tick").data)} }`;
    const r = accept(raw, true);
    expect(r.ok && r.text).toBe(JSON.stringify(of("tick")));
  });

  it("refuses messages stamped more than a minute ahead of its clock, by generatedAt or a tick's time", () => {
    const now = Date.parse("2026-12-27T15:41:00Z");
    const f = of("forecast");
    const t = of("tick");
    const at = (ms: number) => new Date(now + ms).toISOString();
    expect(accept(JSON.stringify({ ...f, data: { ...f.data, generatedAt: at(59_000) } }), true, now).ok).toBe(true);
    expect(accept(JSON.stringify({ ...f, data: { ...f.data, generatedAt: at(61_000) } }), true, now)).toMatchObject({
      ok: false,
      reason: expect.stringMatching(/61 s ahead of the relay's clock/),
    });
    expect(accept(JSON.stringify({ ...t, data: { ...t.data, at: at(120_000) } }), true, now).ok).toBe(false);
  });

  it("rejects unknown fields, other types, junk and binary", () => {
    const f = of("forecast");
    const cases: [string | ArrayBuffer, RegExp][] = [
      [JSON.stringify({ ...f, data: { ...f.data, ask: 0.51 } }), /data contract/],
      [JSON.stringify({ type: "clock", data: { at: "2026-12-27T15:00:00Z" } }), /data contract/],
      [JSON.stringify({ type: "quote", data: {} }), /data contract/],
      ["not json", /not valid JSON/],
      [new ArrayBuffer(8), /text/],
      [" ".repeat(MAX_MESSAGE_BYTES + 1), /over/],
    ];
    for (const [raw, reason] of cases) {
      const r = accept(raw, true);
      expect(r.ok).toBe(false);
      if (!r.ok) expect(r.reason).toMatch(reason);
    }
  });

  it("says where a message fails", () => {
    const f = of("forecast");
    const r = accept(JSON.stringify({ ...f, data: { ...f.data, spot: -1 } }), true);
    expect(!r.ok && r.reason).toMatch(/^fails the data contract: data\.spot: /);
  });
});

describe("Kalshi fields", () => {
  const s = of("signals");

  it("are in the sample, so the test means something", () => {
    expect(s.data.signals.some((x) => x.level !== undefined && x.settlementValue !== undefined)).toBe(true);
  });

  it("are withheld unless shown", () => {
    const r = accept(JSON.stringify(s), false);
    expect(r.ok && r.text).not.toMatch(/"level"|"settlementValue"/);
    expect(r.ok && JSON.parse(r.text).data.signals).toHaveLength(s.data.signals.length);
  });

  it("pass when shown", () => {
    expect(redact(s, true)).toBe(s);
  });

  it("leave other messages alone", () => {
    const f = of("forecast");
    expect(redact(f, false)).toBe(f);
  });
});

describe("clockMessage", () => {
  it("is a valid visitor message with milliseconds", () => {
    const m = ViewerMessage.parse(JSON.parse(clockMessage(Date.parse("2026-12-28T05:00:00.123Z"))));
    expect(m).toEqual({ type: "clock", data: { at: "2026-12-28T05:00:00.123Z" } });
  });
});

describe("addTick", () => {
  const tick = (at: string) => {
    const m = { type: "tick" as const, data: { at, price: 50_000, change24hPct: null } };
    return [m, JSON.stringify(m)] as const;
  };

  it("keeps ticks in order and drops repeats and older ones", () => {
    const [a, ta] = tick("2026-12-28T05:00:00Z");
    const [b, tb] = tick("2026-12-28T05:00:10Z");
    const one = addTick([], a, ta)!;
    const two = addTick(one, b, tb)!;
    expect(two).toEqual([ta, tb]);
    expect(addTick(two, b, tb)).toBeNull();
    expect(addTick(two, a, ta)).toBeNull();
  });

  it(`keeps the last ${MAX_TICKS}`, () => {
    let ticks: string[] = [];
    for (let i = 0; i < MAX_TICKS + 5; i++) {
      const [m, t] = tick(new Date(Date.parse("2026-12-28T05:00:00Z") + i * 10_000).toISOString());
      ticks = addTick(ticks, m, t)!;
    }
    expect(ticks).toHaveLength(MAX_TICKS);
    expect(JSON.parse(ticks.at(-1)!).data.at).toBe("2026-12-28T05:05:40.000Z");
  });
});
