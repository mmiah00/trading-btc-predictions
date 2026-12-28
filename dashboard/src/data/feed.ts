// The live connection: one WebSocket to the relay, kept open.
//
// - After a drop it reconnects, waiting longer each time (1 s, 2 s, 4 s, ...
//   up to 30 s, with some randomness so visitors don't all return at once).
// - A connection that has gone quiet is checked with a ping. With no answer it
//   is abandoned and replaced; a dead connection otherwise looks open for minutes.
// - It estimates how far this computer's clock is from the relay's, so the
//   age of a forecast is right even when a visitor's clock is wrong.
//
// Messages that fail the data contract are dropped here, before the page sees them.
import { ViewerMessage, type Envelope } from "./schema.ts";

export type Phase = "connecting" | "open" | "reconnecting";

export type FeedState = {
  phase: Phase;
  opened: boolean; // has connected at least once
  failures: number; // attempts since the last message that passed the contract
  offsetMs: number; // this clock minus the relay's: positive when this clock runs ahead
};

export const initialFeed: FeedState = { phase: "connecting", opened: false, failures: 0, offsetMs: 0 };

export const RETRY_FIRST_MS = 1_000;
export const RETRY_MAX_MS = 30_000;
export const PING_AFTER_MS = 20_000; // quiet this long: check the connection
export const ANSWER_WITHIN_MS = 10_000; // no answer to the check: reconnect
export const OPEN_WITHIN_MS = 15_000; // a connection attempt that hangs this long is dropped
const CHECK_EVERY_MS = 5_000;
const OFFSET_SAMPLES = 60;

// WebSocket readyState values.
const CONNECTING = 0, OPEN = 1;

type Handlers = { onMessage(m: Envelope): void; onState(s: FeedState): void };
type Options = { WebSocket?: new (url: string) => WebSocket; random?: () => number };

export type Feed = { wake(): void; stop(): void };

export function openFeed(url: string, { onMessage, onState }: Handlers, opts: Options = {}): Feed {
  const Socket = opts.WebSocket ?? globalThis.WebSocket;
  const random = opts.random ?? Math.random;
  let state = initialFeed;
  let ws: WebSocket | undefined;
  let retry: ReturnType<typeof setTimeout> | undefined;
  let startedAt = 0, lastHeard = 0, pingedAt = 0;
  let delay = RETRY_FIRST_MS;
  let samples: number[] = [];
  let stopped = false;

  const set = (patch: Partial<FeedState>) => {
    const next = { ...state, ...patch };
    if (next.phase === state.phase && next.opened === state.opened && next.failures === state.failures && next.offsetMs === state.offsetMs) return;
    state = next;
    onState(state);
  };

  // Arrival time minus send time is the clock offset plus the trip. The smallest
  // recent value is the best estimate. Each connection starts with the relay's
  // clock, so an old saved forecast replayed on connect can't skew it.
  const sample = (sentAt: string) => {
    samples.push(Date.now() - Date.parse(sentAt));
    if (samples.length > OFFSET_SAMPLES) samples.shift();
    set({ offsetMs: Math.min(...samples) });
  };

  function connect() {
    retry = undefined;
    set({ phase: state.opened ? "reconnecting" : "connecting" });
    let sock: WebSocket;
    try {
      sock = new Socket(url);
    } catch {
      return dropped(); // the browser refused to open it; treat it as a failed attempt
    }
    ws = sock;
    startedAt = Date.now();
    sock.onopen = () => {
      lastHeard = Date.now();
      pingedAt = 0;
      samples = [];
      set({ phase: "open", opened: true });
    };
    sock.onmessage = (e: MessageEvent) => {
      lastHeard = Date.now();
      pingedAt = 0;
      if (typeof e.data !== "string" || e.data === "pong") return;
      let json: unknown;
      try {
        json = JSON.parse(e.data);
      } catch {
        return;
      }
      const m = ViewerMessage.safeParse(json);
      if (!m.success) return;
      delay = RETRY_FIRST_MS; // the connection works
      set({ failures: 0 });
      if (m.data.type === "clock") return sample(m.data.data.at);
      if (m.data.type === "forecast") sample(m.data.data.generatedAt);
      onMessage(m.data);
    };
    sock.onclose = () => dropped();
    // An error is always followed by close.
  }

  function dropped() {
    ws = undefined;
    if (stopped) return;
    set({ phase: "reconnecting", failures: state.failures + 1 });
    const wait = delay * (0.75 + random() * 0.5);
    delay = Math.min(delay * 2, RETRY_MAX_MS);
    retry = setTimeout(connect, wait);
  }

  // Detach first: closing a dead connection can take minutes to report back.
  function abandon() {
    const sock = ws;
    if (!sock) return;
    sock.onopen = sock.onmessage = sock.onclose = null;
    sock.close();
    dropped();
  }

  function check() {
    if (!ws) return;
    const now = Date.now();
    if (ws.readyState === CONNECTING) {
      if (now - startedAt > OPEN_WITHIN_MS) abandon();
    } else if (ws.readyState === OPEN) {
      if (pingedAt && now - pingedAt > ANSWER_WITHIN_MS) abandon();
      else if (!pingedAt && now - lastHeard > PING_AFTER_MS) {
        pingedAt = now;
        ws.send("ping");
      }
    }
  }

  // Started on the next turn, so a mount that is undone at once (React's
  // development double mount) never opens a socket.
  retry = setTimeout(connect, 0);
  const timer = setInterval(check, CHECK_EVERY_MS);

  return {
    // The network came back or the tab became visible: retry now, or check now.
    wake() {
      if (stopped) return;
      if (retry !== undefined && state.failures > 0) {
        clearTimeout(retry);
        delay = RETRY_FIRST_MS;
        connect();
      } else check();
    },
    stop() {
      stopped = true;
      clearTimeout(retry);
      clearInterval(timer);
      const sock = ws;
      ws = undefined;
      if (sock) {
        sock.onopen = sock.onmessage = sock.onclose = null;
        sock.close();
      }
    },
  };
}

// The relay's address on this site: ws:// for http pages, wss:// for https.
export function feedUrl(path: string, page: string): string {
  const u = new URL(path, page);
  if (u.protocol === "http:") u.protocol = "ws:";
  else if (u.protocol === "https:") u.protocol = "wss:";
  return u.href;
}
