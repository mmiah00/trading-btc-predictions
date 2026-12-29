# Dashboard build plan (React + TypeScript)

Written December 27, 2026. Turns `btc_dashboard_mockup.html` into a real site. Versions and third-party terms change, so re-check them when you use them.

## 1. What version 1 does

A read-only, single-page **live** site showing what you built and how it has performed. Updates are pushed to open pages without a refresh.

| What | How fresh |
|---|---|
| Forecast fan, dots, countdown, status | every second |
| BTC price | every 10 seconds |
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
| Exchanges | Kraken's, Gemini's and Bitstamp's terms allow showing a price made from their public quotes | Remove the price line or license another source |
| Model inputs | Permission to publish numbers derived from your BTC feeds (exchange or BRTI terms) | No public forecast fan or dots |
| Lawyer | Whether a live public forecast counts as trading advice; disclaimer wording | Show forecasts only after settlement |

## 3. Architecture

```
recorder files + paper trading log                (no inbound web access)
                     │
                     ├──► forecast.R (every 5 min) ──► C++ live publisher
                     │                                     │  one outbound WebSocket
                     │                                     ▼
                     │                     Cloudflare Worker + Durable Object
                     │                                     │  WebSocket push
                     │                                     ▼
                     │                     React app in each visitor's browser
                     │                                     ▲
                     └──► reports.R ──► Worker upload ──► JSON files in Cloudflare R2
```

Three rules:

1. **The browser does no model math.** Probabilities, quantiles and statistics come from your pricing core and R. The page only draws and interpolates.
2. **Redaction happens before publishing.** Anything sent to a browser is public, even if the page never displays it.
3. **No secrets in the front end.** Anything built into React can be read by a visitor, including `VITE_` variables. The publish token and the Access service token stay on your side.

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

**As built (milestone 1, December 28, 2026):** Node 26 LTS (current Vitest and jsdom need Node 22.12 or newer), Vite 8, React 19, TypeScript 7, Zod 4, Vitest 4. Milestone 5 added Wrangler 4 and `@cloudflare/workers-types`. Fonts are Inter and Geist Mono, self-hosted (SIL Open Font License).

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
      data/                 schema.ts, feed.ts, useLiveFeed.ts, useReport.ts
      lib/                  probability.ts, status.ts, format.ts
      components/
        layout/             Header, CurrentPrice, StatusBadge, Footer
        portfolio/          PortfolioSection, BookToggle, StatRow, PnlChart
        market/             MarketSection, PriceChart, ForecastFan, QuantileDots,
                            SignalMarkers, LevelSlider, Countdown
        calibration/        CalibrationChart, CoverageTable
        signals/            SignalTable
        shared/             ChartFrame, Readout, Disclaimer
      App.tsx, Page.tsx
    worker/                 the relay: Worker and Durable Object (wrangler.jsonc)
    scripts/live/           npm run live: stand-in publisher and sample reports
    scripts/preview/        the private preview's token and login check
    e2e/                    browser tests (Playwright)
  publisher/
    live/                   C++ live publisher
    reports/                R scripts, schema/*.json, tests
```

## 6. Data contract (build this first)

| Data | Sent by | When | Path |
|---|---|---|---|
| `forecast` | live publisher | every second | socket |
| `tick` (latest price) | live publisher | when the price changes | socket |
| `history` (24 hours of price) | live publisher | every 5 minutes | socket |
| `signals` | live publisher | every minute; new entries only after settlement | socket |
| `clock` (the relay's time) | relay | first, on every visitor connection | socket |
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

// Percentages of the bankroll, never dollars (Section 14, choice 1).
const Book = z.strictObject({
  days: z.array(z.strictObject({
    date: z.iso.date(), events: z.number().int().nonnegative(), netPct: z.number(),
  })),
  summary: z.strictObject({
    netPct: z.number(),
    events: z.number().int().nonnegative(),
    meanPerEventPct: z.number().nullable(),
    ci95Pct: z.tuple([z.number(), z.number()]).nullable(),
    maxDrawdownPct: z.number().nonnegative(),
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

`strictObject` rejects unknown fields. As built, the schema also has `Clock` and `ViewerMessage` (everything a visitor's socket can receive); a publisher can't send a clock. The Worker imports this same schema and drops any socket message that fails, so a stray `ask` or `fill_price` never reaches a visitor. For the report files, export JSON Schema (`z.toJSONSchema(Portfolio, { target: "draft-7" })`) and have R validate with `jsonvalidate` (`engine = "ajv"`) before uploading.

### The live feed

**As built (milestone 5, December 28, 2026).** The relay is one Cloudflare Worker with one Durable Object, in `dashboard/worker/`. It shares the data contract with the page, so both check messages against the same schema.

| Path | Who | What happens |
|---|---|---|
| `/publish` | the live publisher | WebSocket. Needs `Authorization: Bearer <PUBLISH_TOKEN>`, checked in constant time; with no token set, nobody can publish. A wrong token gets 403 before anything else, so the publisher can tell it from a network fault. |
| `/live` | every visitor | WebSocket, listen-only: anything a visitor sends is ignored. On connecting, a visitor gets the relay's clock, then the latest history, signals and forecast, then the last few ticks. |
| `/reports/portfolio.json`, `/reports/calibration.json` | every visitor | R's files, read from an R2 bucket. Only these two names exist. Served with an ETag, so the page's checks every few minutes cost almost nothing when nothing changed. |

- **Checking:** each publisher message must pass `Envelope`. It is relayed re-serialized from the checked copy, so visitors get exactly what was checked. One that fails is dropped, and the publisher gets `{"type":"rejected","reason":...}` naming the field.
- **Kalshi fields:** strike levels and settlement values are removed by the relay as well, unless `KALSHI_FIELDS` is set to `show` (after written approval). Redaction still happens in the publisher first; this is the second gate.
- **Restarts:** the latest messages are saved in the object's storage, so a visitor arriving after a restart or a quiet spell sees the last state, marked delayed, instead of nothing. The forecast is saved at most every 10 seconds and when the publisher disconnects, which keeps storage writes near 20,000 a day.
- **Cost:** a publisher sending every second keeps the object awake all month, about 324,000 of the 400,000 GB-seconds the $5 plan includes. Incoming messages bill at 20 to 1 (about 4,800 requests a day); messages to visitors are free. Visitors' keep-alive pings are answered without waking the object. Prices as of December 2026.
- **History** is sent every 5 minutes to everyone, not only to new visitors, so a page left open all day keeps a full 24-hour line.

**The page's side** (`src/data/feed.ts`, `useLiveFeed.ts`):

- **Reconnecting:** after a drop it reconnects, waiting 1, 2, 4 seconds and so on, up to 30, with randomness so visitors don't all return at once. It retries at once when the network comes back or the tab is shown again.
- **Dead connections:** a quiet connection is checked with a ping after 20 seconds and replaced if there's no answer within 10. A dead connection can otherwise look open for minutes.
- **Visitor clocks:** the offset is the smallest recent gap between a message's send time and its arrival (the relay's clock on connecting, then each forecast). Ages and countdowns use the corrected time, so a visitor whose clock is a minute off still sees "Live".
- **Badge states:**
  - Connecting
  - Reconnecting, with the age of what is shown
  - No network, when the visitor is offline
  - "Feed unavailable" after three failed attempts
  - Otherwise the forecast's own status. A disconnected socket counts as stale, so the forecast greys out.

**Running it locally:** `npm run live` starts the relay (`wrangler dev`, local storage in `.wrangler/`), uploads sample reports to its local R2 bucket (again every hour), starts a stand-in publisher (`scripts/live/`) and serves the site in live mode on port 5173. The stand-in publisher sends made-up messages on the real cadence: a forecast every second, a tick every 10 seconds, signals every minute and history every 5 minutes. The site asks for `/live` and `/reports/` on its own address, as it will when deployed; the dev server passes them to the relay. A normal `npm run dev` still runs on the sample files.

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

Treat a disconnected socket as stale too. A visitor's clock may be wrong, so estimate the offset from `generatedAt` on arriving messages and use the corrected time. (Both built in milestone 5; see "The live feed".)

## 8. Components

- **`ChartFrame`** measures its width with `ResizeObserver` and passes width and height to its children. Every chart uses it.
- **`PriceChart`** owns the shared vertical scale. History, fan and dots are child layers, so they always line up. History and future use separate horizontal scales, so label the split "Now".
- **Signal markers** are focusable, have text labels, and use shape and fill as well as color.
- **State** stays local: book tab, history range, level. No state library is needed.
- **Empty states** matter. The live tab has no data until you trade real money, so show "No live trades yet" and not a row of zeros.
- **Price resolution:** the 24-hour line is the exchanges' price in 5-minute steps, from the recorder's files (not the settlement index, since December 29: it needs a licence to show); live ticks are appended to it. The older part of the line will look smoother than the newest part.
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
        Middle of Kraken, Gemini and Bitstamp prices.
      </small>
    </section>
  );
}
```

- Pass `live.ticks.at(-1)` and a clock that advances every second.
- Grey out the price when it is delayed.
- This is the middle of three exchanges' prices, not the settlement index your model targets. Say so in "How it works". Since December 29 the forecast is centered on this price too, so the page never shows the index; the settlement can differ slightly from it.

## 9. Publishers

Both run on the server beside the recorder and paper trading (`publisher/README.md`). Neither shares a process with trading, and neither can be reached from outside: they only connect out.

**Live publisher (C++, `publisher/live/`).** Follows the recorder's files as they are written:
- Kraken's, Gemini's and Bitstamp's best quotes: the page's price, the forecast's center, the final minute's "prints" (sampled once a second) and the 24-hour line.
- Not the settlement index Kalshi relays (until December 29 it was the center and the 24-hour line). Showing it needs a CF Benchmarks licence, and Kalshi's terms limit sharing what its API sends (`docs/APPROVALS.md`, kept local). Paper trading and the engine still center on it.

The model's forecast comes from `publisher/forecast.R`, which runs paper trading's model every 5 minutes. Between runs the publisher carries it forward second by second with the pricing core, including the settlement average in the final minute. It sends:
- the forecast every second;
- the price every 10 seconds;
- the 24-hour line every 5 minutes;
- the settled signals every minute;
- everything again on every reconnection.

**Reports (R, `publisher/reports.R`).** Built from paper trading's log and Kalshi's settlement values, and uploaded with a `PUT` to the Worker. The Worker checks each file against the contract before saving it to R2, using the same publish token as the live feed, so no Cloudflare credential sits on the server. Timing:
- the portfolio is rebuilt at :06 and :21 past every hour;
- it counts only settled events, so it never shows an open position. Its `settledThrough` names the last settlement included, and today's day stays open until the 11 PM ET settlement;
- the page re-checks every 3 minutes and says "Update late" when the file is more than 90 minutes old;
- calibration runs once a day, after the New York day ends, on the forecasts `forecast.R` logged.

Rules for both:

- Publish only model-only (Layer 1) probabilities. The blend contains Kalshi prices.
- Publish a signal only after its event has settled, and a day's result only after the day ends.
- If validation fails, nothing is saved or relayed, and the page shows "stale". The publisher logs the Worker's reason.

**Price source.** The exchange feeds the recorder already streams (Choice 4 in Section 14), so there is no extra cost and no extra connection.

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

**Progress (December 28, 2026):** milestones 1 to 7 are done, and 8 has begun. The private preview is online behind its login and shows real data: the live forecast, the exchanges' price and the paper record, from the publishers on the server. Milestone 8 runs two weeks, with the relay keeping a record of anything a visitor would have noticed and alerting on it.

- **Worker, live hook, status states (5):**
  - **Relay:** checks every message against the contract and passes it to every visitor, keeps the last state through restarts, and serves the two report files.
  - **Page:** reconnects by itself, spots dead connections, corrects a visitor's wrong clock, and says which problem it has: reconnecting, no network, or feed unavailable.
  - **Locally:** `npm run live` runs it all. Checked in real browsers on December 28:
    - two windows showed the same price and updated together;
    - an hour settled live: "Settling" for the final minute, then the next hour's forecast and the signal log moved on;
    - a window that went offline said "No network" and recovered on its own;
    - with the relay restarted and no publisher, a new visitor saw the last state marked "Delayed";
    - with the relay stopped, the page said "Reconnecting", then went back to "Live" by itself when it returned.
  - **Tests:** 274 pass. The relay's own tests run the real Workers runtime over real sockets:
    - a wrong token is refused;
    - visitors can't send anything;
    - bad messages are dropped;
    - Kalshi fields are withheld by default;
    - a new visitor gets the latest state;
    - the last state survives a restart.
- **Tests and private preview (6), done December 28:**
  - **One address:** one Worker serves the built page (Workers static assets) and runs the relay. `/live`, `/publish` and `/reports/*` go to the relay; everything else is a file of the page. Only a live build can land in `dist/`, the folder Cloudflare uploads; the sample build goes to `dist-sample/`. The sample files aren't uploaded.
  - **Headers:** the page's files carry a strict security policy (`public/_headers`): only the site's own files, and the one inline theme script named by its hash. They are also marked noindex, can't be framed, and send no referrer. The relay marks its own answers noindex too.
  - **Browser tests (`npm run e2e`, 31 tests, about 40 s):**
    - every sample state at 390 and 1440 px, with no console errors and nothing wider than the screen;
    - the theme switch surviving a reload, and keyboard use of the chart and the slider;
    - the live build as Cloudflare serves it: two visitors see the same messages, nothing breaks the security policy, and "Delayed" shows when the publisher stops and clears when it returns.
  - **CI:** `.github/workflows/dashboard.yml` runs the checks, both builds and the browser tests on every push that touches the dashboard. It holds no Cloudflare credentials; deploying is manual.
  - **The login:** Cloudflare Access on all of the Worker's traffic, allowing only members of the Cloudflare account. Per-version preview addresses are turned off, so there's no second way in. The publisher passes Access with a service token (the `Service Auth` policy action) and still needs the relay's own token. `npm run preview:check` confirms both from outside.
  - **Online (December 28):** deployed to the account's workers.dev address (in `.preview.env`), with the `where-btc-reports` bucket and the publish token set. 19 files uploaded, no sample fixtures. `npm run preview:check` passed: without a login, `/`, `/live`, `/reports/portfolio.json` and `/publish` all go to the Cloudflare login page. The Workers Free plan covers it.
  - **The publisher's pass:** service token `where-btc-publisher` (expires December 28, 2027; renew it before then), with a Service Auth policy on the Worker's Access application. Its ID and secret are in `.preview.env`. The check passed with it: Access lets the token through, and `/publish` still refuses it without the relay's token. Milestone 7's publisher sends the same two headers.
- **C++ live publisher and R reports (7), done December 28:** see Section 9 and `publisher/README.md`.
  - **Online (December 28):** installed on the server with `publisher/deploy/deploy.sh`, after redeploying the Worker. A visitor's view through the login, checked against the contract, showed:
    - the live forecast for the next settlement (model 6, "ok");
    - the exchanges' price every 10 seconds;
    - the past 24 hours of the index;
    - 7 settled signals, with levels and settlement values withheld;
    - the paper record (6 events, +$1.16).
    
    The publisher uses about 32 MB, and the recorder kept running throughout. The Workers Free plan still covers it: the relay is awake all day (about 11,100 of 13,000 GB-s a day), the publisher's messages count as about 4,800 of 100,000 daily requests, and the relay writes to storage about 19,000 times a day (of 100,000).
  - **Price source:** the exchange feeds the recorder already streams (Choice 4). The page credits Kraken, Gemini and Bitstamp instead of CoinGecko.
  - **Reports upload through the Worker:** `PUT /reports/portfolio.json` and `/reports/calibration.json` with the publish token. A file that isn't JSON or fails the contract gets a 400 with the reason, a wrong token a 403, and nothing is saved.
  - **The engine snapshot is replaced by paper trading** for now: the forecast is the same model paper trading uses, and the record is its log from model version 6 on. Real-money results will join when the engine trades.
  - **Tests:** 178 C++ checks (also clean under the address and undefined-behavior sanitizers), 8 R test groups, and 278 dashboard tests.
    - The C++ checks cover: following a file as it is written, rotation, crashed and unreadable files, replays keeping their own clock; the parsers on real recorder lines; the forecast's width against R's; narrowing in the final minute; carrying over into the next hour; and the off, settling and halted states.
  - **Real data:**
    - A 10-minute replay of December 27's files gave 673 messages, all passing the contract (`node scripts/check-publisher.ts messages`). The forecast was off until R's 15:05:25 run, then live, with a width of $266.08 against R's $267.11 for 25 seconds earlier.
    - The reports on the server's paper log passed too.
    - Through the local relay:
      - a viewer received everything;
      - R's upload was saved and served back unchanged, and a bad file and a wrong token were refused;
      - with the relay stopped and restarted, the publisher tried again after 1, 2, 4 and 8 seconds, then reconnected and sent the full state.
- **Private run on real data (8), started December 28:** two weeks on the private preview, from when the watch went online (20:46 UTC, December 28) to January 11, 2027. Done when nothing restricted has reached a visitor, and every problem a visitor would have seen is explained.
  - **Online (December 28):** the Worker with the watch deployed; `npm run preview:check` still passed. The publisher stayed connected through the deploy, with nothing refused. `npm run preview:status` showed the publisher connected, the forecast live and no problems. The alert starts once `WATCH_PING_URL` is set.
  - **The watch (`worker/watch.ts`):** the relay records each moment a visitor would have seen a problem, using the page's own limits (`src/lib/freshness.ts`):
    - no forecast for 5 seconds ("Delayed"), or the forecast off;
    - no price for 60 seconds;
    - the 24-hour line not updated for 15 minutes;
    - the paper record over 90 minutes old ("Update late"), or stuck at an hour more than 3 hours ago (a settlement value missing from Kalshi);
    - the calibration over 30 hours old;
    - any message or file refused for failing the contract.
    
    It explains the expected problems itself: release hours, Kalshi's Thursday maintenance, and short gaps just after a restart. It keeps 30 days, survives restarts, and is shown by `npm run preview:status` (`/status`, which needs the publish token, so it stays private after launch).
  - **Alerts:** the relay checks in with healthchecks.io every 5 minutes and reports any unexplained problem that has lasted 3 minutes, and any refusal. It runs on Cloudflare, so a dead server is noticed too, and healthchecks.io emails if the check-ins stop. Set up with `npm run preview:alerts`.
  - **Leaks:** `npm run preview:audit` watches as a visitor through the login. It checks that every message and file passes the contract (which refuses any field it doesn't name), that Kalshi's levels and settlement values are withheld, and that no signal arrives before its hour has settled. The relay now also refuses anything stamped more than a minute ahead of its clock, since the "settled before generatedAt" rules depend on the publisher's clock.
  - **Tested (December 28):**
    - 299 dashboard tests, including 17 for the watch, and 31 browser tests.
    - On this computer, with a stand-in for healthchecks.io: the publisher stopped for 5 minutes. The record showed "Delayed" from 5 seconds after its last forecast and the price from 60 seconds after its last price, both put down to the publisher being disconnected. The alert went out after 3 minutes, and "ok" went out 4 seconds after the publisher returned.
    - The first try of that test found that Cloudflare unloading the relay between checks (nothing connected) erased the outage. Fixed: the arrival times are saved, and an unload isn't counted as a restart.
    - `npm run preview:audit` on the online preview: 3 minutes, every message passing, 28 signals checked, the longest wait between forecasts 3.5 seconds.
  - **During the run:** nothing to do daily; an alert email means something to look at (the publisher's log on the server: `journalctl -u where-btc-publisher -n 30 -o cat`). About January 4, and again at the end: `npm run preview:status`, and `npm run preview:audit -- --minutes 60`. At the end, also download the two report files and a few messages and read them by hand (Section 12).
  - **Problems the watch couldn't explain itself, and what caused them:**
    - **December 28, 20:55:10 to 20:55:49 UTC, "Delayed" (39 s): not a real gap.** Setting `WATCH_PING_URL` restarted the relay, and Cloudflare kept the connections open through it. The watch took that for waking from hibernation, so it reused arrival times saved 40 seconds earlier and recorded a gap that never happened; the publisher sent every second throughout. Fixed the same day: the relay knows its Worker version, and a new version counts as a restart.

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

1. ~~Show results in dollars, or as a percentage of bankroll?~~ Decided December 29, 2026: as a percentage of the bankroll ($25, Decision 69). Only percentages are published; dollars never reach a browser.
2. ~~Show the live forecast publicly, or only after settlement?~~ Decided December 29, 2026: publicly, live. Delaying it, or showing it only after settlement, stays the fallback if it starts costing the trading its edge.
3. ~~Domain name, and whether the site mentions Kalshi by name.~~ Decided December 29, 2026: no domain for now (the workers.dev address). Kalshi isn't named unless Kalshi approves in writing: its Developer Agreement (§6.4) requires prior written approval for public statements relating to Kalshi. The Section 2 items are the owner's own due diligence; the concerns found so far, with links to each set of terms, are in `docs/APPROVALS.md` (kept local).
4. ~~Where the page's Bitcoin price comes from.~~ Decided December 28, 2026: the exchange feeds the recorder already streams (the middle of Kraken's, Gemini's and Bitstamp's quotes). Check each exchange's terms before going public (Section 2).