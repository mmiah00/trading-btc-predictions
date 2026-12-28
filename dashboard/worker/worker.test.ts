// The relay end to end: the real Workers runtime on a local port, with real
// WebSockets, the way the publisher and browsers will use it.
import { mkdirSync, readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { createTestHarness } from "wrangler";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import type { Envelope } from "../src/data/schema.ts";

const TOKEN = "test-only-token-0123456789abcdef0123456789";
// The Worker also serves the built page from dist/; a fresh checkout may not have built it.
mkdirSync(new URL("../dist", import.meta.url), { recursive: true });
const server = createTestHarness({
  root: fileURLToPath(new URL("..", import.meta.url)),
  workers: [{ configPath: "./wrangler.jsonc", secrets: { PUBLISH_TOKEN: TOKEN } }],
});

const messages = JSON.parse(
  readFileSync(new URL("../public/fixtures/normal/live.json", import.meta.url), "utf8"),
) as Envelope[];
const of = <T extends Envelope["type"]>(type: T) => messages.find((m) => m.type === type) as Extract<Envelope, { type: T }>;
// A forecast told apart from others by when it was made.
const forecastAt = (generatedAt: string) => {
  const f = of("forecast");
  return { ...f, data: { ...f.data, generatedAt } };
};

// Node's WebSocket accepts headers; the browser one (and so the DOM types) does not.
type NodeWebSocket = new (url: string, init: { headers?: Record<string, string> }) => WebSocket;

type Socket = {
  next(ms?: number): Promise<string>;
  quiet(ms?: number): Promise<void>;
  send(m: unknown): void;
  close(): void;
};

let wsBase = "";

function connect(path: string, headers: Record<string, string> = {}): Promise<Socket> {
  const ws = new (WebSocket as unknown as NodeWebSocket)(wsBase + path, { headers });
  const inbox: string[] = [];
  let waiting: ((m: string) => void) | undefined;
  ws.onmessage = (e) => {
    const m = String(e.data);
    if (waiting) {
      const w = waiting;
      waiting = undefined;
      w(m);
    } else inbox.push(m);
  };
  const socket: Socket = {
    next: (ms = 3000) =>
      inbox.length
        ? Promise.resolve(inbox.shift()!)
        : new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
              waiting = undefined;
              reject(new Error(`nothing arrived on ${path} in ${ms} ms`));
            }, ms);
            waiting = (m) => {
              clearTimeout(timer);
              resolve(m);
            };
          }),
    quiet: async (ms = 300) => {
      await new Promise((r) => setTimeout(r, ms));
      expect(inbox).toEqual([]);
    },
    send: (m) => ws.send(typeof m === "string" ? m : JSON.stringify(m)),
    close: () => ws.close(),
  };
  return new Promise((resolve, reject) => {
    ws.onopen = () => resolve(socket);
    ws.onerror = () => reject(new Error(`could not open ${path}`));
  });
}

const publisher = () => connect("/publish", { Authorization: `Bearer ${TOKEN}` });

// A visitor, after the clock and the backlog have arrived.
async function viewer(): Promise<Socket> {
  const v = await connect("/live");
  expect(JSON.parse(await v.next()).type).toBe("clock");
  for (;;) {
    try {
      await v.next(250);
    } catch {
      return v;
    }
  }
}

beforeAll(async () => {
  const { url } = await server.listen();
  wsBase = url.href.replace(/^http/, "ws").replace(/\/$/, "");
}, 60_000);

afterAll(() => server.close());

describe("who may connect", () => {
  const upgrade = (path: string, extra: Record<string, string> = {}) =>
    server.fetch(path, { headers: { Upgrade: "websocket", ...extra } });

  it("refuses a publisher without the right token", async () => {
    for (const auth of [undefined, "Bearer wrong", `Bearer ${TOKEN}x`, TOKEN]) {
      const res = await upgrade("/publish", auth ? { Authorization: auth } : {});
      expect(res.status, String(auth)).toBe(403);
    }
  });

  it("accepts the publisher and visitors", async () => {
    const p = await publisher();
    const v = await connect("/live");
    p.close();
    v.close();
  });

  it("asks for a WebSocket on the socket paths, checking the publisher's token first", async () => {
    expect((await server.fetch("/live")).status).toBe(426);
    expect((await server.fetch("/publish")).status).toBe(403);
    expect((await server.fetch("/publish", { headers: { Authorization: `Bearer ${TOKEN}` } })).status).toBe(426);
  });

  it("knows no other paths (the page's own files are served before the relay sees a request)", async () => {
    for (const path of ["/nothing-here", "/reports/", "/reports/secret.json", "/reports/portfolio.json.bak", "/live/x"])
      expect((await server.fetch(path)).status, path).toBe(404);
  });
});

describe("relaying", () => {
  it("passes a valid message to every visitor, exactly as checked", async () => {
    const [a, b] = [await viewer(), await viewer()];
    const p = await publisher();
    const f = forecastAt("2026-12-27T15:41:29Z");
    p.send(f);
    expect(JSON.parse(await a.next())).toEqual(f);
    expect(await b.next()).toBe(JSON.stringify(f));
    [a, b, p].forEach((s) => s.close());
  });

  it("drops a message that fails the contract and tells the publisher why", async () => {
    const v = await viewer();
    const p = await publisher();
    const f = of("forecast");
    p.send({ ...f, data: { ...f.data, ask: 0.51 } });
    expect(JSON.parse(await p.next())).toMatchObject({ type: "rejected", reason: expect.stringMatching(/data contract/) });
    p.send("junk");
    expect(JSON.parse(await p.next())).toMatchObject({ type: "rejected", reason: "not valid JSON" });
    await v.quiet();
    [v, p].forEach((s) => s.close());
  });

  it("refuses a message stamped ahead of the relay's clock (the settled-before rules rely on it)", async () => {
    const v = await viewer();
    const p = await publisher();
    p.send(forecastAt(new Date(Date.now() + 5 * 60_000).toISOString()));
    expect(JSON.parse(await p.next())).toMatchObject({ type: "rejected", reason: expect.stringMatching(/ahead of the relay's clock/) });
    await v.quiet();
    [v, p].forEach((s) => s.close());
  });

  it("ignores anything a visitor sends", async () => {
    const [a, b] = [await viewer(), await viewer()];
    a.send(forecastAt("2026-12-27T15:41:30Z"));
    await Promise.all([a.quiet(), b.quiet()]);
    [a, b].forEach((s) => s.close());
  });

  it("withholds Kalshi fields by default", async () => {
    const v = await viewer();
    const p = await publisher();
    p.send(of("signals"));
    const got = await v.next();
    expect(got).not.toMatch(/"level"|"settlementValue"/);
    expect(JSON.parse(got).data.signals).toHaveLength(of("signals").data.signals.length);
    [v, p].forEach((s) => s.close());
  });

  it("answers a visitor's ping", async () => {
    const v = await viewer();
    v.send("ping");
    expect(await v.next()).toBe("pong");
    v.close();
  });
});

describe("a new visitor", () => {
  it("gets the clock, then the latest history, signals, forecast and recent ticks", async () => {
    const p = await publisher();
    const ticks = messages.filter((m) => m.type === "tick");
    const f = forecastAt("2026-12-27T15:41:31Z");
    for (const m of [of("history"), of("signals"), f, ...ticks]) p.send(m);
    await new Promise((r) => setTimeout(r, 200));

    const before = Date.now();
    const v = await connect("/live");
    const clock = JSON.parse(await v.next());
    expect(clock.type).toBe("clock");
    expect(Math.abs(Date.parse(clock.data.at) - before)).toBeLessThan(5_000);
    const backlog: string[] = [];
    for (let i = 0; i < 3 + ticks.length; i++) backlog.push(await v.next());
    expect(backlog.map((m) => JSON.parse(m).type)).toEqual(["history", "signals", "forecast", ...ticks.map(() => "tick")]);
    expect(JSON.parse(backlog[2]!)).toEqual(f);
    await v.quiet();
    [v, p].forEach((s) => s.close());
  });

  it("still gets the last state after the relay restarts", async () => {
    const p = await publisher();
    const f = forecastAt("2026-12-27T15:41:32Z");
    p.send(f); // saved when the publisher disconnects, even though one was just saved
    await new Promise((r) => setTimeout(r, 100));
    p.close();
    await new Promise((r) => setTimeout(r, 300));
    await server.getWorker().evictDurableObject("LiveFeed", { name: "btc", webSockets: "close" });

    const v = await connect("/live");
    const got = [];
    for (let i = 0; i < 5; i++) got.push(JSON.parse(await v.next()));
    expect(got.map((m) => m.type)).toEqual(["clock", "history", "signals", "forecast", "tick"]);
    expect(got[3]).toEqual(f);
    v.close();
  });
});

describe("report files", () => {
  it("serves the two reports from R2, with revalidation", async () => {
    const env = await server.getWorker<{ REPORTS: R2BucketLike }>().getEnv();
    const body = JSON.stringify({ hello: "portfolio" });
    await env.REPORTS.put("portfolio.json", body);

    const res = await server.fetch("/reports/portfolio.json");
    expect(res.status).toBe(200);
    expect(res.headers.get("content-type")).toMatch(/application\/json/);
    expect(res.headers.get("cache-control")).toBe("no-cache");
    expect(res.headers.get("x-robots-tag")).toBe("noindex, nofollow");
    expect(await res.text()).toBe(body);

    const etag = res.headers.get("etag")!;
    const again = await server.fetch("/reports/portfolio.json", { headers: { "If-None-Match": etag } });
    expect(again.status).toBe(304);

    expect((await server.fetch("/reports/calibration.json")).status).toBe(404); // not uploaded yet
    expect((await server.fetch("/reports/portfolio.json", { method: "POST", body: "{}" })).status).toBe(405);
  });

  it("takes a report from R only with the token, and only if it passes the data contract", async () => {
    const good = readFileSync(new URL("../public/fixtures/normal/calibration.json", import.meta.url), "utf8");
    const put = (body: string, token = TOKEN, name = "calibration.json") =>
      server.fetch(`/reports/${name}`, { method: "PUT", body, headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" } });

    expect((await put(good, "wrong-token-0123456789abcdef0123456789")).status).toBe(403);
    const broken = await put("{ not json");
    expect(broken.status).toBe(400);
    expect(await broken.text()).toBe("not valid JSON");
    const extra = await put(JSON.stringify({ ...JSON.parse(good), ask: 0.57 })); // a stray Kalshi field
    expect(extra.status).toBe(400);
    expect(await extra.text()).toMatch(/^fails the data contract/);
    const wrongKind = await put(good, TOKEN, "portfolio.json"); // a calibration file is not a portfolio
    expect(wrongKind.status).toBe(400);
    expect((await put(good, TOKEN, "secret.json")).status).toBe(404);
    const ahead = await put(JSON.stringify({ ...JSON.parse(good), generatedAt: new Date(Date.now() + 3_600_000).toISOString() }));
    expect(ahead.status).toBe(400);
    expect(await ahead.text()).toMatch(/ahead of the relay's clock/);
    expect((await server.fetch("/reports/calibration.json")).status).toBe(404); // nothing bad was saved

    const saved = await put(good);
    expect(saved.status).toBe(200);
    const res = await server.fetch("/reports/calibration.json");
    expect(res.headers.get("content-type")).toMatch(/application\/json/);
    expect(await res.text()).toBe(good); // exactly as sent
  });
});

describe("the watch", () => {
  const status = (token?: string) => server.fetch("/status", token ? { headers: { Authorization: `Bearer ${token}` } } : {});
  type Status = { publisherConnected: boolean; forecast: string; watchingSince: string; incidents: { kind: string; cause?: string }[] };

  it("shows its record only with the publish token, and never from a cache", async () => {
    expect((await status()).status).toBe(403);
    expect((await status("wrong-token-0123456789abcdef0123456789")).status).toBe(403);
    const res = await status(TOKEN);
    expect(res.status).toBe(200);
    expect(res.headers.get("cache-control")).toBe("no-store");
    expect(await res.json()).toMatchObject({ watchingSince: expect.any(String), alert: { ok: expect.any(Boolean) } });
  });

  it("sees the publisher, its forecasts, and anything refused", async () => {
    const p = await publisher();
    p.send(forecastAt(new Date(Date.now() - 1000).toISOString()));
    p.send("junk");
    expect(JSON.parse(await p.next())).toMatchObject({ type: "rejected" });
    const body = (await (await status(TOKEN)).json()) as Status;
    expect(body.publisherConnected).toBe(true);
    expect(body.forecast).toBe("ok");
    expect(body.incidents.some((i) => i.kind === "refused" && /not valid JSON/.test(i.cause ?? ""))).toBe(true);
    p.close();
  });
});

type R2BucketLike = { put(key: string, value: string): Promise<unknown> };
