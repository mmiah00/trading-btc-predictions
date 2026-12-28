# Dashboard build plan (React + TypeScript)

Written December 27, 2026. Turns `btc_dashboard_mockup.html` into a real site. Versions and third-party terms change, so re-check them when you use them.

## 1. What version 1 does

A read-only, single-page **live** site showing what you built and how it has performed. Updates are pushed to open pages without a refresh.

| What | How fresh |
|---|---|
| Forecast fan, dots, countdown, status | every second |
| BTC price | about every 10 seconds (CoinGecko's WebSocket limit) |
| Settled signals | as soon as the hour settles |
| Portfolio | a few minutes after every hourly settlement |
| Calibration | once a day |

| Section | Shows |
|---|---|
| Header | Project name, one-line description, data status |
| Current price | Large live BTC price, 24-hour change, time since last update, data credit |
| Portfolio | Live and paper tabs, net result after fees, events traded, average per event with 95% range, largest fall from peak, cumulative chart |
| Price and next settlement | BTC price, settled signals, forecast fan, 50-dot plot, price-level slider, countdown |
| Calibration | Forecast vs outcome, interval coverage, sample sizes |
| Signal log | Settled signals only |
| How it works | Your system in plain words, disclaimers, data credit |

**Not in version 1:** logins, a database, a web server of your own, Kalshi quotes, per-trade profit and loss, alerts, or any control over the trading engine. Your private operations monitor stays separate (R Shiny is the quickest fit).

## 2. Clear these before going public

You can build everything against sample data while waiting. Keep any deployed preview behind a login (for example Cloudflare Access).

| Item | Needed answer | If the answer is no |
|---|---|---|
| Kalshi | Written approval to publish your results, strike levels and settlement values | Drop the restricted fields; if nothing is approved, keep the site private |
| CoinGecko | Which plan covers this site, including serving a cached price file | Remove the price line or license another source |
| Model inputs | Permission to publish numbers derived from your BTC feeds (exchange or BRTI terms) | No public forecast fan or dots |
| Lawyer | Whether a live public forecast counts as trading advice; disclaimer wording | Show forecasts only after settlement |

## 3. Architecture

```
C++ engine ──► local snapshot + logs              (no inbound web access)
                     │
                     ├──► C++ live publisher ◄── CoinGecko WebSocket (price)
                     │          │  one outbound WebSocket
                     │          ▼
                     │    Cloudflare Worker + Durable Object
                     │          │  WebSocket push
                     │          ▼
                     │    React app in each visitor's browser
                     │          ▲
                     └──► R reports ──► JSON files in Cloudflare R2
```

Three rules:

1. **The browser does no model math.** Probabilities, quantiles and statistics come from your pricing core and R. The page only draws and interpolates.
2. **Redaction happens before publishing.** Anything sent to a browser is public, even if the page never displays it.
3. **No secrets in the front end.** Anything built into React can be read by a visitor, including `VITE_` variables. The CoinGecko key and publish token stay on your side.

## 4. Stack

| Job | Choice | Why |
|---|---|---|
| Build tool | Vite (React + TypeScript template) | The app renders in the browser; no server framework needed |
| UI | React 19 | Your choice |
| Live data | Browser WebSocket, Cloudflare Worker and Durable Object | One publisher connection fans out to every visitor |
| Report files | TanStack Query | Retries and cache handling |
| Validation | Zod | One definition gives TypeScript types and a JSON Schema for R |
| Charts | SVG in React, with `d3-scale` and `d3-shape` | The fan plus dot plot is custom; off-the-shelf charts fit it poorly |
| Styling | CSS Modules plus CSS variables | Carry over the mockup's colors and dark mode |
| Tests | Vitest, React Testing Library, Playwright | Logic, components, full page |
| Hosting | Cloudflare (Workers, static assets for the app code, R2) | Budget for Workers Paid, $5 a month minimum |

```bash
npm create vite@latest dashboard -- --template react-ts
cd dashboard
npm install @tanstack/react-query zod d3-scale d3-shape
npm install -D wrangler @types/d3-scale @types/d3-shape vitest @testing-library/react jsdom @playwright/test
```

Turn on `strict` and `noUncheckedIndexedAccess` in the TypeScript config.

**As built (milestone 1, December 28, 2026):** Node 26 LTS (current Vitest and jsdom need Node 22.12 or newer), Vite 8, React 19, TypeScript 7, Zod 4, Vitest 4. Wrangler is added in milestone 5. Fonts are Inter and Geist Mono, self-hosted (SIL Open Font License).

**Look:** liquid metal in two themes. The site is called "Where BTC".

- **Dark:** flowing black chrome with silver highlights and a royal navy glow from below. Navy accents.
- **Light:** white opal metal with a soft rainbow sheen on its curves, like a holographic wrap. Dark purple accents (#240330).

Visitors get their system's setting until they pick one with the sun and moon switch in the header; the choice is remembered on that device. Switching flows from one metal to the other. A full-screen WebGL shader draws the metal. It swirls around the pointer, calms as you scroll to the data, holds still for reduced motion, and falls back to a gradient without WebGL. Content sits on frosted-glass panels with metal edges; sections are numbered and flow into view.

In the chart:

| Mark | Dark | Light |
|---|---|---|
| Price line | pale silver #c4cede | near-black #2b2233 |
| The model: fan, and outcome dots above your level | navy #4f7ef0 | purple #7a3ea6 |
| Other outcome dots | slate #59647f | grey #8a8396 |

Won and lost signals are green and red in both themes. Shape and fill also carry the meaning: ▲ above, ▼ below, filled won, hollow lost. Every color was checked for contrast against its theme's panel (#070b18 dark, #f7f5fa light); the numbers are in `src/index.css`.

## 5. Repository layout

```
trading-btc-predictions/
  dashboard/
    public/fixtures/        sample JSON for every state
    scripts/export-schema.ts
    src/
      data/                 schema.ts, useLiveFeed.ts, useReport.ts
      lib/                  probability.ts, status.ts, format.ts
      components/
        layout/             Header, CurrentPrice, StatusBadge, Footer
        portfolio/          PortfolioSection, BookToggle, StatRow, PnlChart
        market/             MarketSection, PriceChart, ForecastFan, QuantileDots,
                            SignalMarkers, LevelSlider, Countdown
        calibration/        CalibrationChart, CoverageTable
        signals/            SignalTable
        shared/             ChartFrame, Readout, Disclaimer
      App.tsx
  worker/                   live-feed Worker and Durable Object
  publisher/
    live/                   C++ live publisher
    reports/                R scripts, schema/*.json, tests
```

## 6. Data contract (build this first)

| Data | Sent by | When | Path |
|---|---|---|---|
| `forecast` | live publisher | every second | socket |
| `tick` (latest price) | live publisher | when the price changes | socket |
| `history` (24 hours of price) | live publisher | every minute, given to new visitors | socket |
| `signals` | live publisher | every minute; new entries only after settlement | socket |
| `portfolio.json` | R | after every hourly settlement | R2 file |
| `calibration.json` | R | once a day | R2 file |

`src/data/schema.ts`:

```ts
import { z } from "zod";

const time = z.iso.datetime();          // UTC, e.g. 2026-12-27T15:00:00Z
const prob = z.number().min(0).max(1);
const base = { schemaVersion: z.literal(1), generatedAt: time, isSample: z.boolean() };

export const Forecast = z.strictObject({
  ...base,
  settlesAt: time,
  modelVersion: z.string(),
  engineStatus: z.enum(["ok", "halted", "off", "settling"]),
  spot: z.number().positive().nullable(),
  // 50 values at probabilities (i + 0.5) / 50, ascending; null when not publishable
  quantiles: z.array(z.number()).length(50).nullable(),
  fan: z.array(z.strictObject({
    at: time, q05: z.number(), q25: z.number(), q75: z.number(), q95: z.number(),
  })),
});

export const Price = z.strictObject({
  ...base,
  points: z.array(z.tuple([time, z.number().positive()])),
});

export const Signals = z.strictObject({
  ...base,
  signals: z.array(z.strictObject({
    madeAt: time,
    settledAt: time,
    side: z.enum(["above", "below"]),
    modelProbability: prob,
    won: z.boolean(),
    level: z.number().optional(),            // omit unless approved
    settlementValue: z.number().optional(),  // omit unless approved
  })),
});

const Book = z.strictObject({
  days: z.array(z.strictObject({
    date: z.iso.date(), events: z.number().int().nonnegative(), netUsd: z.number(),
  })),
  summary: z.strictObject({
    netUsd: z.number(),
    events: z.number().int().nonnegative(),
    meanPerEventUsd: z.number().nullable(),
    ci95Usd: z.tuple([z.number(), z.number()]).nullable(),
    maxDrawdownUsd: z.number().nonnegative(),
  }),
});

// settledThrough: the last hourly settlement counted; no day may come after it
export const Portfolio = z.strictObject({ ...base, settledThrough: time, live: Book, paper: Book });

export const Calibration = z.strictObject({
  ...base,
  forecasts: z.number().int().nonnegative(),
  events: z.number().int().nonnegative(),
  // low, high: R's 95% range for the observed rate, clustered by event
  bins: z.array(z.strictObject({ forecast: prob, observed: prob, low: prob, high: prob, n: z.number().int() })),
  coverage50: prob.nullable(),
  coverage90: prob.nullable(),
});

export const Tick = z.strictObject({
  at: time, price: z.number().positive(), change24hPct: z.number().nullable(),
});

// Every socket message has this shape
export const Envelope = z.discriminatedUnion("type", [
  z.strictObject({ type: z.literal("forecast"), data: Forecast }),
  z.strictObject({ type: z.literal("tick"), data: Tick }),
  z.strictObject({ type: z.literal("history"), data: Price }),
  z.strictObject({ type: z.literal("signals"), data: Signals }),
]);

export type Envelope = z.infer<typeof Envelope>;
export type Tick = z.infer<typeof Tick>;
export type Forecast = z.infer<typeof Forecast>;
export type Price = z.infer<typeof Price>;
export type Signals = z.infer<typeof Signals>;
export type Portfolio = z.infer<typeof Portfolio>;
export type Calibration = z.infer<typeof Calibration>;
```

`strictObject` rejects unknown fields. The Worker imports this same schema and drops any socket message that fails, so a stray `ask` or `fill_price` never reaches a visitor. For the report files, export JSON Schema (`z.toJSONSchema(Portfolio, { target: "draft-7" })`) and have R validate with `jsonvalidate` (`engine = "ajv"`) before uploading.

### The live feed

`worker/index.ts`:

```ts
import { DurableObject } from "cloudflare:workers";
import { Envelope } from "../dashboard/src/data/schema";

interface Env { FEED: DurableObjectNamespace<LiveFeed>; PUBLISH_TOKEN: string }

export default {
  async fetch(req: Request, env: Env) {
    const path = new URL(req.url).pathname;
    if (req.headers.get("Upgrade") !== "websocket" || !["/live", "/publish"].includes(path))
      return new Response("Not found", { status: 404 });
    if (path === "/publish" && req.headers.get("Authorization") !== `Bearer ${env.PUBLISH_TOKEN}`)
      return new Response("Forbidden", { status: 403 });
    return env.FEED.get(env.FEED.idFromName("btc")).fetch(req);
  },
};

export class LiveFeed extends DurableObject<Env> {
  private latest = new Map<string, string>();

  async fetch(req: Request) {
    const role = new URL(req.url).pathname === "/publish" ? "publisher" : "viewer";
    const [client, server] = Object.values(new WebSocketPair()) as [WebSocket, WebSocket];
    this.ctx.acceptWebSocket(server, [role]);
    if (role === "viewer") for (const msg of this.latest.values()) server.send(msg);
    return new Response(null, { status: 101, webSocket: client });
  }

  webSocketMessage(ws: WebSocket, raw: string | ArrayBuffer) {
    if (!this.ctx.getTags(ws).includes("publisher") || typeof raw !== "string") return;
    let json: unknown;
    try { json = JSON.parse(raw); } catch { return; }
    const msg = Envelope.safeParse(json);
    if (!msg.success) return;
    this.latest.set(msg.data.type, raw);
    if (msg.data.type === "history") return;   // only sent to new visitors
    for (const viewer of this.ctx.getWebSockets("viewer")) viewer.send(raw);
  }
}
```

Add the Durable Object binding and migration in `wrangler.jsonc`, and set the token with `wrangler secret put PUBLISH_TOKEN`.

`src/data/useLiveFeed.ts`:

```ts
import { useEffect, useState } from "react";
import { Envelope, type Forecast, type Price, type Signals, type Tick } from "./schema";

type Live = {
  connected: boolean; ticks: Tick[];
  forecast?: Forecast; history?: Price; signals?: Signals;
};

function reduce(s: Live, m: Envelope): Live {
  switch (m.type) {
    case "tick": return { ...s, ticks: [...s.ticks.slice(-999), m.data] };
    case "forecast": return { ...s, forecast: m.data };
    case "history": return { ...s, history: m.data };
    case "signals": return { ...s, signals: m.data };
  }
}

export function useLiveFeed(url: string): Live {
  const [live, setLive] = useState<Live>({ connected: false, ticks: [] });
  useEffect(() => {
    let ws: WebSocket, timer: number, delay = 1000, stopped = false;
    const connect = () => {
      ws = new WebSocket(url);
      ws.onopen = () => { delay = 1000; setLive((s) => ({ ...s, connected: true })); };
      ws.onmessage = (e) => {
        const msg = Envelope.safeParse(JSON.parse(e.data));
        if (msg.success) setLive((s) => reduce(s, msg.data));
      };
      ws.onclose = () => {
        setLive((s) => ({ ...s, connected: false }));
        if (stopped) return;
        timer = window.setTimeout(connect, delay + Math.random() * 500);
        delay = Math.min(delay * 2, 30_000);
      };
    };
    connect();
    return () => { stopped = true; clearTimeout(timer); ws.close(); };
  }, [url]);
  return live;
}
```

## 7. Key logic

**Probability above a level** (`lib/probability.ts`), interpolated from the 50 quantiles:

```ts
export type Above = { p: number; bound: "exact" | "atLeast" | "atMost" };

export function probAbove(level: number, q: number[]): Above {
  const probAt = (i: number) => (i + 0.5) / q.length;
  if (level < q[0]!) return { p: 1 - probAt(0), bound: "atLeast" };
  if (level > q[q.length - 1]!) return { p: 1 - probAt(q.length - 1), bound: "atMost" };
  const hi = q.findIndex((v) => v >= level);
  if (hi === 0) return { p: 1 - probAt(0), bound: "exact" };
  const lo = hi - 1;
  const w = (level - q[lo]!) / (q[hi]! - q[lo]! || 1);
  return { p: 1 - (probAt(lo) + w * (probAt(hi) - probAt(lo))), bound: "exact" };
}
```

The 5th, 25th, 75th and 95th percentiles are `q[2]`, `q[12]`, `q[37]` and `q[47]`.

**What the page is allowed to claim** (`lib/status.ts`):

```ts
import type { Forecast } from "../data/schema";

export type Status = "live" | "stale" | "halted" | "off" | "settling" | "waiting";

export function deriveStatus(f: Forecast, now: number): Status {
  if (f.engineStatus === "halted" || f.engineStatus === "off") return f.engineStatus;
  if (now >= Date.parse(f.settlesAt)) return "waiting";
  if (now - Date.parse(f.generatedAt) > 5_000) return "stale";
  return f.engineStatus === "settling" ? "settling" : "live";
}
```

| Status | Page behavior |
|---|---|
| live | Normal |
| settling | Label the final minute; freeze the forecast |
| stale, halted, off | Grey out or hide the forecast and say when it was last updated |
| waiting | "Waiting for the next event" |

Treat a disconnected socket as stale too. A visitor's clock may be wrong, so estimate the offset from `generatedAt` on arriving messages and use the corrected time.

## 8. Components

- **`ChartFrame`** measures its width with `ResizeObserver` and passes width and height to its children. Every chart uses it.
- **`PriceChart`** owns the shared vertical scale. History, fan and dots are child layers, so they always line up. History and future use separate horizontal scales, so label the split "Now".
- **Signal markers** are focusable, have text labels, and use shape and fill as well as color.
- **State** stays local: book tab, history range, level. No state library is needed.
- **Empty states** matter. The live tab has no data until you trade real money, so show "No live trades yet" and not a row of zeros.
- **Price resolution:** backfill from CoinGecko's one-day data (5-minute steps), then append live ticks. The older part of the line will look smoother than the newest part.
- **Redraw cost:** the forecast changes every second, so memoize the history line.

### Current price

`components/layout/CurrentPrice.tsx` sits at the top of the page and reads the newest `tick`:

```tsx
import type { Tick } from "../../data/schema";

const usd = new Intl.NumberFormat("en-US", { style: "currency", currency: "USD" });

export function CurrentPrice({ tick, now }: { tick?: Tick; now: number }) {
  if (!tick) return <p>Waiting for the Bitcoin price…</p>;
  const age = Math.max(0, Math.round((now - Date.parse(tick.at)) / 1000));
  const change = tick.change24hPct;
  return (
    <section data-stale={age > 60}>
      <p>Bitcoin now</p>
      <strong>{usd.format(tick.price)}</strong>
      {change !== null && (
        <span>{change >= 0 ? "Up" : "Down"} {Math.abs(change).toFixed(2)}% in 24 hours</span>
      )}
      <small>
        {age > 60 ? "Price delayed. " : ""}Updated {age} s ago.{" "}
        <a href="https://www.coingecko.com/en/api">Data provided by CoinGecko</a>
      </small>
    </section>
  );
}
```

- Pass `live.ticks.at(-1)` and a clock that advances every second.
- Grey out the price when it is delayed.
- This is CoinGecko's market-wide price, not the settlement index your model targets. Say so in "How it works". It can differ slightly from the center of the forecast.

## 9. Publishers

**Live publisher (C++).** Reuse the recorder's WebSocket code and call the pricing core directly. It reads the engine snapshot, computes quantiles and fan bands, holds the CoinGecko socket and sends messages to the Worker. It never shares a process with the engine, so a dashboard fault can't affect trading.

**Reports (R).** Portfolio and calibration from the Parquet logs, clustered by event, uploaded with a credential that can write only to the public bucket. The portfolio is rebuilt a few minutes after every hourly settlement and counts only settled events, so it never shows an open position. Its `settledThrough` names the last settlement included, and today's day stays open until the 11 PM ET settlement. The page re-checks every 3 minutes and says "Update late" when the file is more than 90 minutes old. Calibration runs once a day, after the New York day ends.

Rules for both:

- Publish only model-only (Layer 1) probabilities. The blend contains Kalshi prices.
- Publish a signal only after its event has settled, and a day's result only after the day ends.
- If validation fails, send nothing and alert yourself. The page will show "stale".

**Price cost.** CoinGecko's WebSocket needs a paid plan (Basic: $35 monthly, or $29 a month billed yearly) and is labelled beta. At 0.1 credit per update and one update every 10 seconds, a month is about 26,000 of the 100,000 credits. If the socket drops, poll once a minute until it returns. Your visitor count doesn't change this usage.

## 10. Testing

| Level | Cover |
|---|---|
| Unit | `probAbove` (ends, middle, monotonic), `deriveStatus` (each state), formatting of negatives |
| Schema | Every fixture passes; a fixture with an extra `ask` field fails |
| Component | Empty live book, paper disclaimer visible, hidden level and settlement fields |
| End to end | Loads at phone and desktop widths, dark mode, keyboard use, stale feed |
| Worker | Wrong token rejected; visitor messages ignored; bad messages not forwarded |
| Live connection | Reconnects after a drop; a new visitor gets the latest state |
| Publishers | Unsettled signals never appear; banned fields are never sent |

Fixtures to create: normal, stale, halted, settling, no trades, long losing streak, restricted fields removed.

## 11. Milestones

| # | Milestone | Size | Done when | Depends on |
|---|---|---|---|---|
| 0 | Send the Kalshi and CoinGecko questions | S | Both sent | Nothing |
| 1 | Scaffold, schema, fixtures | S | Fixtures validate in CI | Nothing |
| 2 | Layout, theme, portfolio section | M | Matches the mockup at both widths | 1 |
| 3 | Price chart, fan, dots, slider | L | Layers align on resize; keyboard works | 1 |
| 4 | Calibration and signal log | S | Renders from fixtures, including empty | 1 |
| 5 | Worker, live hook, status states | L | A test script's messages appear in two open browsers | 2–4 |
| 6 | Tests and private preview deploy | M | Tests pass; preview is behind a login | 5 |
| 7 | C++ live publisher and R reports | L | Both send valid data from real logs | Model phase 1 forecast log |
| 8 | Private run on real data | M | Two weeks with no leaks or unexplained gaps | 6, 7, paper trading |
| 9 | Public launch | S | Checklist below is complete | Section 2 cleared |

Start with 1, then 3. The chart is the hardest part and will test whether the data contract is right.

**Progress (December 28, 2026):** milestones 1 to 4 are done on sample data. Every section of the page is built; what remains is the live data (milestones 5 to 7).

- **Price chart (3):** the layers share one vertical scale and are re-measured on resize. Arrow keys read the price and the forecast, every signal is reachable by Tab, and a "Show the numbers" table repeats the chart in text. The component tests cover the live, delayed, halted, offline, waiting and restricted states.
- **Portfolio (2):** Live and Paper tabs show the report's four numbers and the running total against break-even, with the largest fall from a peak shaded. When the 95% range includes zero, the page says the result is not yet clearly different from zero. An empty live record says "No live trades yet". The paper tab carries the hypothetical-results notice. Checked at desktop and phone widths, in both themes.
- **Calibration and signal log (4):**
  - **Calibration:** plots the model's chance against how often it happened, one dot per bin sized by its forecast count. Each dot has R's 95% range, clustered by event, so a reader can tell noise from a real miss; the contract now carries `low` and `high` per bin. Beside the chart: how often the fan's 50% and 90% ranges held, against those targets.
  - **Signal log:** lists the last 24 hours of settled signals, newest first, and compares the wins with the number the model expected. It is a table on wide screens and one card per signal on phones. Results are shown by fill and word; withheld strike levels and settlement values never appear.
  - **Empty states:** the "Just launched" sample state shows every section with no data.

## 12. Launch checklist

- [ ] Written approvals saved for every item in section 2
- [ ] Sample banner removed only when `isSample` is false on every file
- [ ] Downloaded public JSON files inspected by hand for restricted fields
- [ ] No keys in the repository or built JavaScript
- [ ] Disclaimers present; hypothetical wording sits next to paper results
- [ ] CoinGecko credit and link visible by the chart
- [ ] Engine machine accepts no connections from the site

## 13. Decision log entry

Logged as **Decision 77** in `docs/COMPLETE-PLAN.md` (December 28, 2026): the dashboard is a live React/TypeScript app with no path to the engine and no Kalshi quotes; TypeScript is used for the dashboard only. It amends Decision 9: the dashboard is built early against sample data, and the public launch stays last.

## 14. Choices still yours

1. Show results in dollars, or as a percentage of bankroll (which hides account size)?
2. Show the live forecast publicly, or only after settlement?
3. Domain name, and whether the site mentions Kalshi by name (ask them).
4. Where the page's Bitcoin price comes from: CoinGecko, or the exchange feeds the recorder already streams (Coinbase, Kraken, Bitstamp, Gemini). The exchange feeds need no new source and sit closer to the settlement index; check each exchange's terms for showing its prices on a public site. Decide before milestone 7.