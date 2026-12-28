// The stand-in publisher: streams the simulator's messages to the relay, the
// way the C++ live publisher will. Keeps running if the relay restarts.
//
//   npm run live                              starts everything, this included
//   npm run live:publish                      just this, to a relay on 127.0.0.1:8787
//   npm run live:publish -- --engine halted   pretend trading is halted (or: off)
//   npm run preview:publish                   to the private preview, using .preview.env
//
// Settings come from the environment: RELAY_URL (the site's address; default
// the local relay), PUBLISH_TOKEN (default: the local .dev.vars), and on the
// preview CF_ACCESS_CLIENT_ID and CF_ACCESS_CLIENT_SECRET, the service token
// that lets it through Cloudflare Access. None of them is ever printed.
import { readFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { Sim, type Engine } from "./sim.ts";

export const LOCAL_RELAY = "http://127.0.0.1:8787";
const DEV_VARS = new URL("../../.dev.vars", import.meta.url);

// The token the local relay reads (wrangler dev loads .dev.vars).
export function devVarsToken(): string | undefined {
  try {
    const line = readFileSync(DEV_VARS, "utf8").split("\n").find((l) => l.startsWith("PUBLISH_TOKEN="));
    return line?.slice("PUBLISH_TOKEN=".length).trim().replace(/^"(.*)"$/, "$1") || undefined;
  } catch {
    return undefined;
  }
}

const localToken = () => process.env.PUBLISH_TOKEN || devVarsToken();

// Node's WebSocket accepts headers; the browser one (and so the DOM types) does not.
type NodeWebSocket = new (url: string, init: { headers: Record<string, string> }) => WebSocket;

// Cloudflare turns away clients that don't say what they are, so this one does.
const USER_AGENT = "where-btc-publisher/1.0";

// What every request to the relay carries: who this is, the relay's token, and
// on the preview the Access service token.
export function relayHeaders(token: string, env: NodeJS.ProcessEnv = process.env): Record<string, string> {
  const headers: Record<string, string> = { "User-Agent": USER_AGENT, Authorization: `Bearer ${token}` };
  if (env.CF_ACCESS_CLIENT_ID && env.CF_ACCESS_CLIENT_SECRET) {
    headers["CF-Access-Client-Id"] = env.CF_ACCESS_CLIENT_ID;
    headers["CF-Access-Client-Secret"] = env.CF_ACCESS_CLIENT_SECRET;
  }
  return headers;
}

// The relay's publish address for a site address: https://x/ -> wss://x/publish.
export const publishUrl = (site: string) => new URL("/publish", site).href.replace(/^http/, "ws");

type Options = { url: string; token: string; engine?: Engine; log?: (line: string) => void };

const wholeSecond = () => Math.floor(Date.now() / 1000) * 1000;
const dollars = new Intl.NumberFormat("en-US", { style: "currency", currency: "USD" });

export function publish({ url, token, engine = "ok", log = console.log }: Options): { stop(): void } {
  const sim = new Sim(Date.now(), engine);
  let ws: WebSocket | undefined;
  let open = false, stopped = false, delay = 1_000, sent = 0, lastNow = 0;
  let retry: ReturnType<typeof setTimeout> | undefined;
  let timer: ReturnType<typeof setTimeout> | undefined;

  const send = (now: number, everything = false) => {
    for (const m of sim.messages(now, everything)) {
      ws?.send(JSON.stringify(m));
      sent++;
    }
  };

  const headers = relayHeaders(token);

  // A failed handshake looks the same as a network fault; ask over plain HTTP which it was.
  const why = async () => {
    try {
      const res = await fetch(url.replace(/^ws/, "http"), { headers, redirect: "manual" });
      if (res.status === 426) return "the relay accepted the token but the connection failed";
      if (res.status === 403 && res.headers.get("content-type")?.startsWith("text/plain"))
        return "the relay refused the token (check PUBLISH_TOKEN, or .dev.vars locally)";
      if ([302, 401, 403].includes(res.status))
        return "Cloudflare Access turned the publisher away (check CF_ACCESS_CLIENT_ID and CF_ACCESS_CLIENT_SECRET in .preview.env)";
      return `the relay answered ${res.status}`;
    } catch {
      return `nothing is answering at ${url}`;
    }
  };

  const connect = () => {
    const sock = new (WebSocket as unknown as NodeWebSocket)(url, { headers });
    ws = sock;
    sock.onopen = () => {
      open = true;
      delay = 1_000;
      log(`connected to the relay at ${url}`);
      send(wholeSecond(), true);
    };
    sock.onmessage = (e) => {
      const m = JSON.parse(String(e.data)) as { type?: string; reason?: string };
      if (m.type === "rejected") log(`the relay dropped a message: ${m.reason}`);
    };
    sock.onclose = async () => {
      const was = open;
      open = false;
      ws = undefined;
      if (stopped) return;
      const wait = delay;
      delay = Math.min(delay * 2, 10_000);
      log(`${was ? "lost the relay" : await why()}; trying again in ${wait / 1000} s`);
      if (!stopped) retry = setTimeout(connect, wait);
    };
  };

  // One step a second, just after each whole second. A timer can fire a little
  // early or late, so every second since the last step is sent, in order (up
  // to a few; after a long pause, such as a sleeping laptop, it jumps to now).
  // The simulation keeps time while the relay is away, as the real one would.
  let minute = 0;
  const step = () => {
    if (stopped) return;
    const now = wholeSecond();
    const from = lastNow && now - lastNow <= 5_000 ? lastNow + 1_000 : now;
    for (let t = from; t <= now; t += 1_000) {
      if (open) send(t);
      else sim.advance(t);
    }
    lastNow = Math.max(lastNow, now);
    if (Math.floor(now / 60_000) !== minute) {
      if (minute && open) log(`${sent} messages in the last minute · Bitcoin ${dollars.format(sim.priceAt(now))} (made up)`);
      minute = Math.floor(now / 60_000);
      sent = 0;
    }
    timer = setTimeout(step, 1_000 - (Date.now() % 1_000) + 5);
  };

  connect();
  step();
  return {
    stop() {
      stopped = true;
      clearTimeout(retry);
      clearTimeout(timer);
      ws?.close();
    },
  };
}

if (import.meta.main) {
  const { values } = parseArgs({
    options: { url: { type: "string", default: publishUrl(process.env.RELAY_URL || LOCAL_RELAY) }, engine: { type: "string", default: "ok" } },
  });
  const engine = values.engine as Engine;
  if (!["ok", "halted", "off"].includes(engine)) throw new Error("--engine must be ok, halted or off");
  const token = localToken();
  if (!token) {
    console.error("No publish token. Run `npm run live` once to make a local one; for the preview, `npm run preview:token`.");
    process.exit(1);
  }
  const p = publish({ url: values.url, token, engine });
  process.on("SIGINT", () => {
    p.stop();
    process.exit(0);
  });
}
