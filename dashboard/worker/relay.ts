// What the relay does with each publisher message, kept free of Cloudflare
// types so it can be tested on its own. A message is relayed only if it passes
// the data contract; it is re-serialized from the checked copy, so visitors get
// exactly what was checked and nothing else.
import type { z } from "zod";
import { Envelope } from "../src/data/schema.ts";

export const MAX_MESSAGE_BYTES = 512 * 1024; // the 24-hour history is about 10 KB
export const MAX_TICKS = 30; // recent ticks kept for new visitors (about 5 minutes)
// A message stamped later than this past the relay's own clock is refused: the
// "settled before generatedAt" rules rely on the publisher's clock being right.
export const MAX_AHEAD_MS = 60_000;

export type Kind = Envelope["type"];
export type Accepted = { ok: true; type: Kind; text: string; message: Envelope };
export type Rejected = { ok: false; reason: string };

// Strike levels and settlement values come from Kalshi. They are withheld
// unless the Worker is told to show them (after written approval).
export function redact(m: Envelope, showKalshi: boolean): Envelope {
  if (m.type !== "signals" || showKalshi) return m;
  const signals = m.data.signals.map(({ level: _level, settlementValue: _value, ...rest }) => rest);
  return { ...m, data: { ...m.data, signals } };
}

export function accept(raw: string | ArrayBuffer, showKalshi: boolean, now = Date.now()): Accepted | Rejected {
  if (typeof raw !== "string") return { ok: false, reason: "send text messages, not binary" };
  if (raw.length > MAX_MESSAGE_BYTES) return { ok: false, reason: `message is over ${MAX_MESSAGE_BYTES} bytes` };
  let json: unknown;
  try {
    json = JSON.parse(raw);
  } catch {
    return { ok: false, reason: "not valid JSON" };
  }
  const parsed = Envelope.safeParse(json);
  if (!parsed.success) return { ok: false, reason: contractError(parsed.error) };
  const ahead = aheadOfClock(parsed.data.type === "tick" ? parsed.data.data.at : parsed.data.data.generatedAt, now);
  if (ahead) return { ok: false, reason: ahead };
  const message = redact(parsed.data, showKalshi);
  return { ok: true, type: message.type, text: JSON.stringify(message), message };
}

// Why a time can't be accepted, if it is ahead of the relay's clock.
export function aheadOfClock(at: string, now: number): string | undefined {
  const ahead = Date.parse(at) - now;
  if (ahead > MAX_AHEAD_MS) return `stamped ${Math.round(ahead / 1000)} s ahead of the relay's clock: check the publisher's clock`;
  return undefined;
}

// Milliseconds kept: the page measures clock offsets with it.
export const clockMessage = (now: number) => JSON.stringify({ type: "clock", data: { at: new Date(now).toISOString() } });

// Recent ticks in time order, newest last. Null when the tick is no newer
// than the last one, so it is neither kept nor relayed.
export function addTick(ticks: readonly string[], m: Extract<Envelope, { type: "tick" }>, text: string): string[] | null {
  const last = ticks.at(-1);
  if (last && Date.parse((JSON.parse(last) as typeof m).data.at) >= Date.parse(m.data.at)) return null;
  return [...ticks, text].slice(-MAX_TICKS);
}

// The first problem with something that failed the data contract, said so the sender can find it.
export function contractError(error: z.ZodError): string {
  const issue = error.issues[0];
  const where = issue?.path.length ? `${issue.path.join(".")}: ` : "";
  return `fails the data contract: ${where}${issue?.message ?? "invalid"}`;
}
