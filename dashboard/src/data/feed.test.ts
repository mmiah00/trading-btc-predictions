import { readFileSync } from "node:fs";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { ANSWER_WITHIN_MS, feedUrl, initialFeed, openFeed, OPEN_WITHIN_MS, PING_AFTER_MS, type Feed, type FeedState } from "./feed.ts";
import type { Envelope } from "./schema.ts";

const messages = JSON.parse(
  readFileSync(new URL("../../public/fixtures/normal/live.json", import.meta.url), "utf8"),
) as Envelope[];
const sampleForecast = messages.find((m) => m.type === "forecast")!;
const iso = (t: number) => new Date(t).toISOString();
const forecast = (generatedAt: number) => ({ ...sampleForecast, data: { ...sampleForecast.data, generatedAt: iso(generatedAt) } });
const clock = (at: number) => ({ type: "clock", data: { at: iso(at) } });

class FakeSocket {
  static made: FakeSocket[] = [];
  readyState = 0;
  sent: string[] = [];
  closed = false;
  onopen: (() => void) | null = null;
  onmessage: ((e: { data: unknown }) => void) | null = null;
  onclose: (() => void) | null = null;
  url: string;
  constructor(url: string) {
    this.url = url;
    FakeSocket.made.push(this);
  }
  send(m: string) {
    this.sent.push(m);
  }
  close() {
    this.closed = true;
    this.readyState = 3;
  }
  // What the network does:
  open() {
    this.readyState = 1;
    this.onopen?.();
  }
  receive(m: unknown) {
    this.onmessage?.({ data: typeof m === "string" ? m : JSON.stringify(m) });
  }
  drop() {
    this.readyState = 3;
    this.onclose?.();
  }
}

const sockets = () => FakeSocket.made;
const latest = () => FakeSocket.made.at(-1)!;

let feed: Feed;
let states: FeedState[];
let got: Envelope[];
const state = () => states.at(-1)!;

function start() {
  states = [];
  got = [];
  feed = openFeed("ws://site/live", { onMessage: (m) => got.push(m), onState: (s) => states.push(s) }, {
    WebSocket: FakeSocket as unknown as new (url: string) => WebSocket,
    random: () => 0.5, // no jitter
  });
  vi.advanceTimersByTime(0);
}

beforeEach(() => {
  vi.useFakeTimers({ now: Date.parse("2026-12-28T15:00:00Z") });
  FakeSocket.made = [];
});

afterEach(() => {
  feed?.stop();
  vi.useRealTimers();
});

describe("connecting", () => {
  it("opens on the next turn, so a mount undone at once opens nothing", () => {
    const f = openFeed("ws://site/live", { onMessage: () => {}, onState: () => {} }, { WebSocket: FakeSocket as never });
    f.stop();
    vi.advanceTimersByTime(60_000);
    expect(sockets()).toHaveLength(0);
  });

  it("stays connecting (where it starts), then says open", () => {
    start();
    expect(latest().url).toBe("ws://site/live");
    expect(states).toEqual([]);
    expect(initialFeed).toMatchObject({ phase: "connecting", opened: false });
    latest().open();
    expect(state()).toMatchObject({ phase: "open", opened: true, failures: 0 });
  });

  it("treats a socket the browser refuses to open as a failed attempt", () => {
    let calls = 0;
    class Refused extends FakeSocket {
      constructor(url: string) {
        if (++calls === 1) throw new Error("SecurityError");
        super(url);
      }
    }
    states = [];
    feed = openFeed("ws://site/live", { onMessage: () => {}, onState: (s) => states.push(s) }, {
      WebSocket: Refused as unknown as new (url: string) => WebSocket,
      random: () => 0.5,
    });
    vi.advanceTimersByTime(0);
    expect(state()).toMatchObject({ failures: 1 });
    vi.advanceTimersByTime(1_000);
    expect(sockets()).toHaveLength(1);
  });

  it("drops an attempt that hangs and tries again", () => {
    start();
    vi.advanceTimersByTime(OPEN_WITHIN_MS + 5_000);
    expect(sockets()[0]!.closed).toBe(true);
    vi.advanceTimersByTime(1_000);
    expect(sockets()).toHaveLength(2);
    expect(state()).toMatchObject({ phase: "connecting", opened: false, failures: 1 });
  });
});

describe("messages", () => {
  it("passes only messages that pass the contract", () => {
    start();
    latest().open();
    const f = forecast(Date.now() - 200);
    const tick = messages.find((m) => m.type === "tick")!;
    for (const m of [clock(Date.now()), f, "pong", "junk", { type: "quote", data: {} }, { ...tick, data: { ...tick.data, ask: 1 } }, tick])
      latest().receive(m);
    expect(got).toEqual([f, tick]); // the clock is used here, not passed on
  });
});

describe("reconnecting", () => {
  it("waits 1, 2, 4 ... seconds, up to 30, and starts over once messages arrive", () => {
    start();
    latest().open();
    latest().receive(clock(Date.now()));
    const waits: number[] = [];
    for (let i = 0; i < 7; i++) {
      latest().drop();
      const before = sockets().length;
      let waited = 0;
      while (sockets().length === before) {
        vi.advanceTimersByTime(250);
        waited += 250;
      }
      waits.push(waited);
    }
    expect(waits).toEqual([1_000, 2_000, 4_000, 8_000, 16_000, 30_000, 30_000]);
    expect(state()).toMatchObject({ phase: "reconnecting", opened: true, failures: 7 });

    latest().open();
    latest().receive(clock(Date.now()));
    expect(state().failures).toBe(0);
    latest().drop();
    vi.advanceTimersByTime(1_000);
    expect(sockets()).toHaveLength(9);
  });

  it("keeps waiting longer when the relay accepts and then closes at once", () => {
    start();
    latest().open();
    latest().drop();
    vi.advanceTimersByTime(1_000);
    latest().open();
    latest().drop();
    vi.advanceTimersByTime(1_000);
    expect(sockets()).toHaveLength(2); // the second wait is 2 s: nothing valid arrived in between
    vi.advanceTimersByTime(1_000);
    expect(sockets()).toHaveLength(3);
  });

  it("retries at once when woken (back online, tab shown)", () => {
    start();
    latest().open();
    latest().drop();
    feed.wake();
    expect(sockets()).toHaveLength(2);
  });

  it("stops for good", () => {
    start();
    latest().open();
    const s = latest();
    feed.stop();
    expect(s.closed).toBe(true);
    s.drop();
    vi.advanceTimersByTime(120_000);
    expect(sockets()).toHaveLength(1);
  });
});

describe("a quiet connection", () => {
  it("is not pinged while messages arrive", () => {
    start();
    latest().open();
    for (let i = 0; i < 60; i++) {
      latest().receive(forecast(Date.now()));
      vi.advanceTimersByTime(1_000);
    }
    expect(latest().sent).toEqual([]);
  });

  it("is pinged, kept when it answers, and replaced when it doesn't", () => {
    start();
    latest().open();
    vi.advanceTimersByTime(PING_AFTER_MS + 5_000);
    expect(latest().sent).toEqual(["ping"]);
    latest().receive("pong");
    vi.advanceTimersByTime(ANSWER_WITHIN_MS + 5_000);
    expect(sockets()).toHaveLength(1);

    vi.advanceTimersByTime(PING_AFTER_MS);
    expect(latest().sent).toEqual(["ping", "ping"]);
    const dead = latest();
    vi.advanceTimersByTime(ANSWER_WITHIN_MS + 5_000);
    expect(dead.closed).toBe(true);
    expect(state().phase).toBe("reconnecting");
    vi.advanceTimersByTime(2_000);
    expect(sockets()).toHaveLength(2);
  });

  it("is checked at once when woken", () => {
    start();
    latest().open();
    vi.advanceTimersByTime(PING_AFTER_MS + 1_000); // a check is due but hasn't run
    latest().sent = [];
    vi.setSystemTime(Date.now() + 30_000); // a sleeping tab: timers paused, the clock moved on
    feed.wake();
    expect(latest().sent).toEqual(["ping"]);
  });
});

describe("clock offset", () => {
  it("is the smallest recent delay, so a replayed old forecast can't skew it", () => {
    start();
    latest().open();
    const ahead = 7_000; // this computer's clock runs 7 s fast
    latest().receive(clock(Date.now() - ahead - 50)); // 50 ms trip
    expect(state().offsetMs).toBe(7_050);
    latest().receive(forecast(Date.now() - ahead - 3_600_000)); // the relay's saved forecast, an hour old
    expect(state().offsetMs).toBe(7_050);
    latest().receive(forecast(Date.now() - ahead - 30)); // a fresh one, 30 ms trip
    expect(state().offsetMs).toBe(7_030);
  });

  it("starts over on each connection", () => {
    start();
    latest().open();
    latest().receive(clock(Date.now() - 7_000));
    latest().drop();
    vi.advanceTimersByTime(1_000);
    latest().open();
    latest().receive(clock(Date.now() + 2_000)); // the clock was corrected meanwhile
    expect(state().offsetMs).toBe(-2_000);
  });
});

describe("feedUrl", () => {
  it("uses ws:// on http pages and wss:// on https pages", () => {
    expect(feedUrl("/live", "http://127.0.0.1:5173/?state=x")).toBe("ws://127.0.0.1:5173/live");
    expect(feedUrl("/live", "https://where-btc.example/")).toBe("wss://where-btc.example/live");
  });
});
