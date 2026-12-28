// Made-up live messages, a stand-in for the C++ live publisher (milestone 7).
// Bitcoin follows a random walk second by second at the paper-trading log's
// spread; the forecast, fan and 50 outcomes come from the same formulas as
// the sample files. Every message says isSample: true.
//
// Cadence, as the real publisher will send:
//   forecast  every second
//   tick      every 10 seconds (CoinGecko's limit)
//   signals   every minute; an hour's signals appear once it settles
//   history   every 5 minutes (24 hours in 5-minute steps)
import { Envelope, type Forecast, type Signal } from "../../src/data/schema.ts";
import { base, cents, forecast, HOUR, iso, MIN, Phi, random, settleSd, SIGMA, SPOT } from "../fixtures.ts";

const SECOND = 1_000;
const STEP = 5 * MIN; // history resolution
const PER_SECOND = SIGMA / Math.sqrt(60);

export type Engine = "ok" | "halted" | "off";

export class Sim {
  private readonly start: number;
  private readonly early: [number, number][] = []; // 5-minute points before the start
  private readonly prices: number[] = []; // one per second from the start
  private readonly gauss: () => number;
  private engine: Engine;

  constructor(start: number, engine: Engine = "ok", seed = 101) {
    this.start = Math.floor(start / SECOND) * SECOND;
    this.engine = engine;
    const r = random(seed);
    this.gauss = r.gauss;
    // The past 24 hours, walked backwards from today's level.
    const first = Math.floor(this.start / STEP) * STEP;
    this.early.push([first, SPOT]);
    for (let t = first - STEP; t >= first - 24 * HOUR - STEP; t -= STEP)
      this.early.unshift([t, this.early[0]![1] * (1 - SIGMA * Math.sqrt(5) * this.gauss())]);
    this.prices.push(SPOT);
  }

  setEngine(engine: Engine) {
    this.engine = engine;
  }

  // Bitcoin at time t: second by second since the start, 5-minute steps before.
  priceAt(t: number): number {
    if (t >= this.start) {
      const i = Math.floor((t - this.start) / SECOND);
      return this.prices[Math.min(i, this.prices.length - 1)]!;
    }
    const i = Math.round((t - this.early[0]![0]) / STEP);
    return this.early[Math.min(this.early.length - 1, Math.max(0, i))]![1];
  }

  // Walk forward to `now` (a whole second).
  advance(now: number) {
    while (this.start + this.prices.length * SECOND <= now)
      this.prices.push(this.prices.at(-1)! * (1 + PER_SECOND * this.gauss()));
  }

  forecast(now: number): Forecast {
    const settlesAt = Math.ceil((now + 1) / HOUR) * HOUR;
    const status = this.engine !== "ok" ? this.engine : settlesAt - now <= MIN ? "settling" : "ok";
    return forecast(now, status, this.engine === "off" ? null : cents(this.priceAt(now)));
  }

  tick(now: number) {
    // CoinGecko's market-wide price differs a little from the settlement index.
    const price = cents(this.priceAt(now) * (1 + 0.00008 * this.gauss()));
    const dayAgo = this.priceAt(now - 24 * HOUR);
    return { at: iso(now), price, change24hPct: Math.round((price / dayAgo - 1) * 10_000) / 100 };
  }

  history(now: number) {
    const points: [string, number][] = [];
    for (let t = Math.floor(now / STEP) * STEP - 24 * HOUR; t <= now; t += STEP) points.push([iso(t), cents(this.priceAt(t))]);
    return { ...base(now), points };
  }

  // The settlement value: the mean of the 60 one-second prints before the hour.
  private settlementValue(settle: number, g: () => number): number {
    if (settle - MIN < this.start) return cents(this.priceAt(settle) + 4 * g());
    let sum = 0;
    for (let t = settle - MIN; t < settle; t += SECOND) sum += this.priceAt(t);
    return cents(sum / 60);
  }

  // Signals for the hours settled in the last 24 hours. Each hour draws from
  // its own seed, so an hour's signals never change once published.
  signals(now: number) {
    const out: Signal[] = [];
    for (let settle = Math.floor(now / HOUR) * HOUR; settle > now - 24 * HOUR; settle -= HOUR) {
      const { u, gauss } = random(settle / HOUR);
      const value = this.settlementValue(settle, gauss); // one value per hour, shared by its signals
      for (const minutesBefore of [30, 15]) {
        if (u() < 0.5) continue;
        const madeAt = settle - minutesBefore * MIN + 11_000;
        const p0 = this.priceAt(madeAt);
        const sd = settleSd(p0, settle - madeAt);
        const level = Math.round((p0 + 0.9 * sd * gauss()) / 100) * 100;
        const pAbove = 1 - Phi((level - p0) / sd);
        const side = u() < 0.5 ? "above" : "below";
        out.push({
          madeAt: iso(madeAt),
          settledAt: iso(settle),
          side,
          modelProbability: Math.round((side === "above" ? pAbove : 1 - pAbove) * 1000) / 1000,
          won: side === "above" ? value >= level : value < level,
          level,
          settlementValue: value,
        });
      }
    }
    out.sort((a, b) => Date.parse(a.madeAt) - Date.parse(b.madeAt));
    return { ...base(now), signals: out };
  }

  // What to send at `now`. `everything` on (re)connecting, so the relay has the full state.
  messages(now: number, everything = false): Envelope[] {
    this.advance(now);
    const out: Envelope[] = [];
    if (everything || now % STEP === 0) out.push({ type: "history", data: this.history(now) });
    if (everything || now % MIN === 0) out.push({ type: "signals", data: this.signals(now) });
    out.push({ type: "forecast", data: this.forecast(now) });
    if (everything || now % (10 * SECOND) === 0) out.push({ type: "tick", data: this.tick(now) });
    return out.map((m) => Envelope.parse(m)); // never send what the relay would drop
  }
}
