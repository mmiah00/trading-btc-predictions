// The live relay: a Cloudflare Worker and one Durable Object. The same Worker
// serves the built page (wrangler.jsonc, "assets"); only these paths reach this code:
//
//   /publish   WebSocket for the live publisher. Needs the PUBLISH_TOKEN secret.
//   /live      WebSocket for visitors. Listen-only: anything a visitor sends is ignored.
//   /reports/portfolio.json, /reports/calibration.json   R's report files, read from R2. R's reports job
//              uploads them here with PUT and the PUBLISH_TOKEN; each is checked before it is saved.
//   /status    The watch's record of what visitors would have seen (worker/watch.ts). Needs the PUBLISH_TOKEN.
//
// Each publisher message is checked against the data contract and relayed to
// every visitor; one that fails is dropped and the publisher is told why. A new
// visitor gets the Worker's clock, then the latest of each kind of message.
// Once a minute the relay checks what visitors would be seeing, keeps a record of
// any problem, and checks in with the alert service (WATCH_PING_URL, if set).
// The trading engine is never reachable from here: the publisher connects out.
import { DurableObject } from "cloudflare:workers";
import { reportFiles } from "../src/data/schema.ts";
import { accept, addTick, aheadOfClock, clockMessage, contractError, type Accepted, type Kind } from "./relay.ts";
import { Watch, type Saved } from "./watch.ts";

export interface Env {
  FEED: DurableObjectNamespace<LiveFeed>;
  REPORTS: R2Bucket;
  PUBLISH_TOKEN?: string;
  // "show" relays Kalshi strike levels and settlement values; anything else withholds them.
  KALSHI_FIELDS?: string;
  // A healthchecks.io check's ping URL: the relay checks in every 5 minutes, and says when visitors see a problem.
  WATCH_PING_URL?: string;
  // Which Worker version is running (wrangler.jsonc, "version_metadata"): a new one tells the watch it restarted.
  VERSION?: { id: string };
}

const REPORTS = { "portfolio.json": reportFiles.portfolio, "calibration.json": reportFiles.calibration } as const;
const MAX_REPORT_BYTES = 1024 * 1024; // a year of daily results is about 30 KB
const MIN_TOKEN_LENGTH = 32;
// Storage writes are limited, and the forecast comes every second. A new
// visitor after a restart gets a forecast at most this old, marked delayed.
const SAVE_FORECAST_EVERY_MS = 10_000;
const CHECK_EVERY_MS = 60_000; // the watch
const PING_EVERY_MS = 5 * 60_000; // and the alert service, sooner when the answer changes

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
    if (pathname === "/status") {
      if (!(await authorized(req, env.PUBLISH_TOKEN))) return text("Forbidden", 403);
      return env.FEED.getByName("btc").fetch(new Request("https://relay/status"));
    }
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
  const ahead = aheadOfClock(parsed.data.generatedAt, Date.now());
  if (ahead) return text(ahead, 400);
  // The times ride along, so the watch can tell when the page will call the file late without reading it.
  const customMetadata: Record<string, string> = { generatedAt: parsed.data.generatedAt };
  if ("settledThrough" in parsed.data) customMetadata.settledThrough = parsed.data.settledThrough;
  await env.REPORTS.put(name, body, { httpMetadata: { contentType: "application/json; charset=utf-8" }, customMetadata });
  return text("Saved", 200);
}

type Kept = Exclude<Kind, "tick">;
const KEPT: readonly Kept[] = ["history", "signals", "forecast"]; // the order a new visitor gets them

export class LiveFeed extends DurableObject<Env> {
  private latest = new Map<Kept, string>(); // the newest message of each kind, as visitors get it
  private ticks: string[] = [];
  private forecastSavedAt = 0;
  private watch!: Watch; // set before any request or alarm is handled
  private watchSavedAt = 0;

  constructor(ctx: DurableObjectState, env: Env) {
    super(ctx, env);
    // Visitors' keep-alive pings are answered without waking the object.
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
    // After a restart or a quiet spell, pick up the last saved messages, so a
    // new visitor sees the last state (marked delayed) instead of nothing.
    void ctx.blockConcurrencyWhile(async () => {
      const saved = await ctx.storage.get<string>([...KEPT, "ticks", "watch"]);
      for (const kind of KEPT) {
        const m = saved.get(kind);
        if (m) this.latest.set(kind, m);
      }
      this.ticks = JSON.parse(saved.get("ticks") ?? "[]") as string[];
      const now = Date.now();
      const watching = saved.get("watch");
      const coldStart = ctx.getWebSockets().length === 0; // waking from hibernation, or a deploy, keeps them
      this.watch = new Watch(watching ? (JSON.parse(watching) as Saved) : undefined, now, coldStart, env.VERSION?.id);
      if (ctx.getWebSockets("publisher").length) this.watch.publisherConnected(now);
      if ((await ctx.storage.getAlarm()) === null) await ctx.storage.setAlarm(nextCheck(now));
    });
  }

  override fetch(req: Request): Response {
    if (new URL(req.url).pathname === "/status")
      return Response.json(this.watch.status(Date.now()), { headers: { "Cache-Control": "no-store", ...COMMON } });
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
    } else {
      this.watch.publisherConnected(Date.now());
      this.saveWatch(Date.now(), true);
    }
    return new Response(null, { status: 101, webSocket: client });
  }

  override webSocketMessage(ws: WebSocket, raw: string | ArrayBuffer): void {
    if (!this.ctx.getTags(ws).includes("publisher")) return; // visitors can only listen
    const now = Date.now();
    const msg = accept(raw, this.env.KALSHI_FIELDS === "show", now);
    if (!msg.ok) {
      ws.send(JSON.stringify({ type: "rejected", reason: msg.reason }));
      this.watch.refused(now, msg.reason);
      this.saveWatch(now);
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
    const m = msg.message;
    if (m.type === "forecast") this.watch.forecast(now, m.data.engineStatus);
    else if (m.type === "tick") this.watch.tick(now);
    else if (m.type === "history") this.watch.history(now);
    this.saveWatch(now);
  }

  override webSocketClose(ws: WebSocket): void {
    if (this.ctx.getTags(ws).includes("publisher")) {
      // Keep the publisher's last forecast, so later visitors see how it ended.
      const forecast = this.latest.get("forecast");
      if (forecast) this.save("forecast", forecast);
      if (!this.ctx.getWebSockets("publisher").some((other) => other !== ws)) {
        this.watch.publisherGone(Date.now());
        this.saveWatch(Date.now(), true);
      }
    }
    try {
      ws.close(1000, "closed");
    } catch {
      // Already closed.
    }
  }

  override webSocketError(ws: WebSocket): void {
    this.webSocketClose(ws);
  }

  // Once a minute: what visitors would be seeing, kept in the record, and the alert service told.
  override async alarm(): Promise<void> {
    const now = Date.now();
    try {
      for (const name of ["portfolio", "calibration"] as const) {
        const head = await this.env.REPORTS.head(`${name}.json`);
        const meta = head?.customMetadata ?? {};
        if (head) this.watch.report(name, Date.parse(meta.generatedAt ?? "") || head.uploaded.getTime(), Date.parse(meta.settledThrough ?? "") || undefined);
      }
      this.watch.check(now);
      this.saveWatch(now, true);
      await this.ping(now);
    } finally {
      await this.ctx.storage.setAlarm(nextCheck(now));
    }
  }

  private async ping(now: number): Promise<void> {
    const url = this.env.WATCH_PING_URL;
    if (!url) return;
    const { ok, problems } = this.watch.alert(now);
    if (ok === this.watch.pinged.ok && now - this.watch.pinged.at < PING_EVERY_MS - 10_000) return;
    try {
      const res = await fetch(ok ? url : `${url.replace(/\/$/, "")}/fail`, {
        method: "POST",
        body: ok ? "ok: visitors see live data" : problems.join("\n"),
        headers: { "User-Agent": "where-btc-watch/1.0" },
        signal: AbortSignal.timeout(10_000),
      });
      if (res.ok) {
        this.watch.pinged = { at: now, ok };
        this.saveWatch(now, true);
      }
    } catch {
      // Tried again next minute. If the check-ins stop altogether, the alert service raises the alarm itself.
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

  // The watch's record changes rarely, but a fault could change it every second: save a change at most every 10
  // seconds, and everything on the minute and when the publisher comes or goes, so the arrival times survive the
  // relay going down.
  private saveWatch(now: number, force = false): void {
    const changed = this.watch.takeChanged();
    if (!force && (!changed || now - this.watchSavedAt < 10_000)) {
      if (changed) this.watch.markChanged(); // keep it for the next save
      return;
    }
    this.watchSavedAt = now;
    this.save("watch", JSON.stringify(this.watch.save()));
  }

  // Not awaited: losing the newest copy in a crash only means a new visitor
  // briefly sees an older message.
  private save(key: string, value: string): void {
    void this.ctx.storage.put(key, value, { allowUnconfirmed: true });
  }
}

// 5 seconds past the next minute.
const nextCheck = (now: number) => now - (now % CHECK_EVERY_MS) + CHECK_EVERY_MS + 5_000;
