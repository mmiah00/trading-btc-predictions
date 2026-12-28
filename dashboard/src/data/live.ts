// Page state built from socket messages. The live hook (useLiveFeed.ts) and
// the sample-data replay both feed messages through `reduce`, so components
// can't tell them apart.
import { Envelope, type Forecast, type Price, type Signals, type Tick } from "./schema.ts";

export type Live = {
  connected: boolean;
  ticks: Tick[];
  forecast?: Forecast;
  history?: Price;
  signals?: Signals;
};

export const emptyLive: Live = { connected: false, ticks: [] };

const MAX_TICKS = 1000;

export function reduce(s: Live, m: Envelope): Live {
  switch (m.type) {
    case "tick": {
      // A reconnect replays recent ticks; keep only ones newer than the last.
      const last = s.ticks.at(-1);
      if (last && Date.parse(m.data.at) <= Date.parse(last.at)) return s;
      return { ...s, ticks: [...s.ticks.slice(-(MAX_TICKS - 1)), m.data] };
    }
    case "forecast":
      return { ...s, forecast: m.data };
    case "history":
      return { ...s, history: m.data };
    case "signals":
      return { ...s, signals: m.data };
  }
}

// Parse one raw message. Anything that fails the schema is dropped.
export function parseMessage(raw: unknown): Envelope | null {
  const msg = Envelope.safeParse(raw);
  return msg.success ? msg.data : null;
}

export function replay(messages: unknown[], start: Live = emptyLive): Live {
  return messages.reduce<Live>((s, raw) => {
    const m = parseMessage(raw);
    return m ? reduce(s, m) : s;
  }, start);
}
