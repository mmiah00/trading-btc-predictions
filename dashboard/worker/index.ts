// The live relay: a Cloudflare Worker and one Durable Object. The same Worker
// serves the built page (wrangler.jsonc, "assets"); only these paths reach this code:
//
//   /publish   WebSocket for the live publisher. Needs the PUBLISH_TOKEN secret.
//   /live      WebSocket for visitors. Listen-only: anything a visitor sends is ignored.
//   /reports/portfolio.json, /reports/calibration.json   R's report files, read from R2. R's reports job
//              uploads them here with PUT and the PUBLISH_TOKEN; each is checked before it is saved.
//
// Each publisher message is checked against the data contract and relayed to
// every visitor; one that fails is dropped and the publisher is told why. A new
// visitor gets the Worker's clock, then the latest of each kind of message.
// The trading engine is never reachable from here: the publisher connects out.
import { DurableObject } from "cloudflare:workers";
import { reportFiles } from "../src/data/schema.ts";
import { accept, addTick, clockMessage, contractError, type Accepted, type Kind } from "./relay.ts";

export interface Env {
  FEED: DurableObjectNamespace<LiveFeed>;
  REPORTS: R2Bucket;
  PUBLISH_TOKEN?: string;
  // "show" relays Kalshi strike levels and settlement values; anything else withholds them.
  KALSHI_FIELDS?: string;
}

const REPORTS = { "portfolio.json": reportFiles.portfolio, "calibration.json": reportFiles.calibration } as const;
const MAX_REPORT_BYTES = 1024 * 1024; // a year of daily results is about 30 KB
const MIN_TOKEN_LENGTH = 32;
// Storage writes are limited, and the forecast comes every second. A new
// visitor after a restart gets a forecast at most this old, marked delayed.
const SAVE_FORECAST_EVERY_MS = 10_000;

// On everything the relay answers. The page's own files get theirs from public/_headers.
const COMMON = { "X-Robots-Tag": "noindex, nofollow", "X-Content-Type-Options": "nosniff" };

const text = (body: string, status: number, headers: Record<string, string> = {}) =>
  new Response(body, { status, headers: { "Content-Type": "text/plain; charset=utf-8", ...COMMON, ...headers } });

export default {
  async fetch(req, env): Promise<Response> {
    const { pathname } = new URL(req.url);
    if (pathname === "/live" || pathname === "/publish") {
      // The token first, so a publisher can tell a wrong token from a network fault.
      if (pathname === "/publish" && !(await authorized(req, env.PUBLISH_TOKEN))) return text("Forbidden", 403);
      if (req.headers.get("Upgrade")?.toLowerCase() !== "websocket")
        return text("Expected a WebSocket", 426, { Upgrade: "websocket" });
      return env.FEED.getByName("btc").fetch(req);
    }
    if (pathname.startsWith("/reports/")) return report(req, env, pathname.slice("/reports/".length));
    return text("Not found", 404);
  },
} satisfies ExportedHandler<Env>;

// Compares hashes, so the check takes the same time however much of the token matches.
async function authorized(req: Request, token: string | undefined): Promise<boolean> {
  if (!token || token.length < MIN_TOKEN_LENGTH) return false; // no secret set: nobody can publish
  const hash = (s: string) => crypto.subtle.digest("SHA-256", new TextEncoder().encode(s));
  const [given, wanted] = await Promise.all([hash(req.headers.get("Authorization") ?? ""), hash(`Bearer ${token}`)]);
  return crypto.subtle.timingSafeEqual(given, wanted);
}

async function report(req: Request, env: Env, name: string): Promise<Response> {
  if (!Object.hasOwn(REPORTS, name)) return text("Not found", 404);
  if (req.method === "PUT") return upload(req, env, name as keyof typeof REPORTS);
  if (req.method !== "GET" && req.method !== "HEAD") return text("Method not allowed", 405, { Allow: "GET, HEAD, PUT" });
  const object = await env.REPORTS.get(name, { onlyIf: req.headers });
  if (!object) return text("Not found", 404);
  const headers = {
    "Content-Type": "application/json; charset=utf-8",
    "Cache-Control": "no-cache", // revalidate every time: the portfolio changes every hour
    ETag: object.httpEtag,
    ...COMMON,
  };
  if (!("body" in object)) return new Response(null, { status: 304, headers }); // unchanged since the visitor's copy
  return new Response(req.method === "HEAD" ? null : object.body, { headers });
}

// R's reports job replaces a report. Only a file that passes the data contract is saved, exactly as sent, so a bad
// file never reaches visitors; the reply says what was wrong.
async function upload(req: Request, env: Env, name: keyof typeof REPORTS): Promise<Response> {
  if (!(await authorized(req, env.PUBLISH_TOKEN))) return text("Forbidden", 403);
  const body = await req.text();
  if (body.length > MAX_REPORT_BYTES) return text(`report is over ${MAX_REPORT_BYTES} bytes`, 413);
  let json: unknown;
  try {
    json = JSON.parse(body);
  } catch {
    return text("not valid JSON", 400);
  }
  const parsed = REPORTS[name].safeParse(json);
  if (!parsed.success) return text(contractError(parsed.error), 400);
  await env.REPORTS.put(name, body, { httpMetadata: { contentType: "application/json; charset=utf-8" } });
  return text("Saved", 200);
}

type Kept = Exclude<Kind, "tick">;
const KEPT: readonly Kept[] = ["history", "signals", "forecast"]; // the order a new visitor gets them

export class LiveFeed extends DurableObject<Env> {
  private latest = new Map<Kept, string>(); // the newest message of each kind, as visitors get it
  private ticks: string[] = [];
  private forecastSavedAt = 0;

  constructor(ctx: DurableObjectState, env: Env) {
    super(ctx, env);
    // Visitors' keep-alive pings are answered without waking the object.
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
    // After a restart or a quiet spell, pick up the last saved messages, so a
    // new visitor sees the last state (marked delayed) instead of nothing.
    void ctx.blockConcurrencyWhile(async () => {
      const saved = await ctx.storage.get<string>([...KEPT, "ticks"]);
      for (const kind of KEPT) {
        const m = saved.get(kind);
        if (m) this.latest.set(kind, m);
      }
      this.ticks = JSON.parse(saved.get("ticks") ?? "[]") as string[];
    });
  }

  override fetch(req: Request): Response {
    const role = new URL(req.url).pathname === "/publish" ? "publisher" : "viewer";
    const { 0: client, 1: server } = new WebSocketPair();
    this.ctx.acceptWebSocket(server, [role]);
    if (role === "viewer") {
      server.send(clockMessage(Date.now()));
      for (const kind of KEPT) {
        const m = this.latest.get(kind);
        if (m) server.send(m);
      }
      for (const t of this.ticks) server.send(t);
    }
    return new Response(null, { status: 101, webSocket: client });
  }

  override webSocketMessage(ws: WebSocket, raw: string | ArrayBuffer): void {
    if (!this.ctx.getTags(ws).includes("publisher")) return; // visitors can only listen
    const msg = accept(raw, this.env.KALSHI_FIELDS === "show");
    if (!msg.ok) {
      ws.send(JSON.stringify({ type: "rejected", reason: msg.reason }));
      return;
    }
    if (!this.remember(msg)) return;
    for (const viewer of this.ctx.getWebSockets("viewer")) {
      try {
        viewer.send(msg.text);
      } catch {
        // Already closing; that visitor reconnects and gets the latest state.
      }
    }
  }

  override webSocketClose(ws: WebSocket): void {
    // Keep the publisher's last forecast, so later visitors see how it ended.
    const forecast = this.latest.get("forecast");
    if (forecast && this.ctx.getTags(ws).includes("publisher")) this.save("forecast", forecast);
    try {
      ws.close(1000, "closed");
    } catch {
      // Already closed.
    }
  }

  // Keeps the message for new visitors. False when it should not be relayed.
  private remember({ text: m, message }: Accepted): boolean {
    if (message.type === "tick") {
      const ticks = addTick(this.ticks, message, m);
      if (!ticks) return false;
      this.ticks = ticks;
      this.save("ticks", JSON.stringify(ticks));
      return true;
    }
    this.latest.set(message.type, m);
    if (message.type === "forecast") {
      const now = Date.now();
      if (now - this.forecastSavedAt < SAVE_FORECAST_EVERY_MS) return true;
      this.forecastSavedAt = now;
    }
    this.save(message.type, m);
    return true;
  }

  // Not awaited: losing the newest copy in a crash only means a new visitor
  // briefly sees an older message.
  private save(key: string, value: string): void {
    void this.ctx.storage.put(key, value, { allowUnconfirmed: true });
  }
}
