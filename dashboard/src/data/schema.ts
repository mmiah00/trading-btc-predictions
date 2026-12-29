// The data contract between the publishers (C++ live publisher, R reports)
// and the page. Everything a visitor's browser receives must pass
// these schemas. strictObject rejects unknown fields, so a stray `ask` or
// `fill_price` can never reach a visitor; the Worker drops any socket message
// that fails, and R validates the report files against the exported JSON
// Schema (scripts/export-schema.ts) before uploading.
//
// The refinements below are the publishing rules from the build plan. JSON
// Schema can't express them, so R must check them too (milestone 7).
import { z } from "zod";

const time = z.iso.datetime(); // UTC with a Z, e.g. 2026-12-27T15:00:00Z
const prob = z.number().min(0).max(1);
const usd = z.number().positive();
const base = { schemaVersion: z.literal(1), generatedAt: time, isSample: z.boolean() };

const ms = (t: string) => Date.parse(t);
const rising = (xs: number[]) => xs.every((x, i) => i === 0 || x >= xs[i - 1]!);

export const QUANTILES = 50; // values at probabilities (i + 0.5) / 50

export const Forecast = z
  .strictObject({
    ...base,
    settlesAt: time,
    modelVersion: z.string(),
    engineStatus: z.enum(["ok", "halted", "off", "settling"]),
    spot: usd.nullable(), // the forecast's center: the middle of three exchanges' prices
    // Model-only (layer 1) quantiles, ascending; null when not publishable.
    quantiles: z.array(usd).length(QUANTILES).nullable(),
    // The fan from now to settlement: 5th, 25th, 75th and 95th percentiles.
    fan: z.array(z.strictObject({ at: time, q05: usd, q25: usd, q75: usd, q95: usd })),
  })
  .refine((f) => f.quantiles === null || rising(f.quantiles), {
    error: "quantiles must be in ascending order",
    path: ["quantiles"],
  })
  .refine((f) => f.fan.every((b) => b.q05 <= b.q25 && b.q25 <= b.q75 && b.q75 <= b.q95), {
    error: "each fan band must satisfy q05 <= q25 <= q75 <= q95",
    path: ["fan"],
  })
  .refine((f) => rising(f.fan.map((b) => ms(b.at))) && f.fan.every((b) => ms(b.at) <= ms(f.settlesAt)), {
    error: "fan times must rise and end by settlement",
    path: ["fan"],
  });

export const Price = z
  .strictObject({
    ...base,
    points: z.array(z.tuple([time, usd])),
  })
  .refine((p) => rising(p.points.map(([t]) => ms(t))), {
    error: "price points must be in time order",
    path: ["points"],
  });

export const Signal = z
  .strictObject({
    madeAt: time,
    settledAt: time,
    side: z.enum(["above", "below"]),
    modelProbability: prob, // the model's chance that this side wins
    won: z.boolean(),
    // Kalshi-derived. Omit both unless Kalshi approves publishing them.
    level: usd.optional(), // the round price; "above" wins when settlementValue >= level
    settlementValue: usd.optional(),
  })
  .refine((s) => ms(s.madeAt) < ms(s.settledAt), { error: "a signal must be made before it settles" });

export const Signals = z
  .strictObject({ ...base, signals: z.array(Signal) })
  .superRefine((s, ctx) => {
    s.signals.forEach((sig, i) => {
      if (ms(sig.settledAt) > ms(s.generatedAt))
        ctx.addIssue({ code: "custom", message: "unsettled signal: publish only after settlement", path: ["signals", i] });
    });
  });

// Results are percentages of the bankroll each trade was sized for, never
// dollars: the account's size is not published.
const Day = z.strictObject({
  date: z.iso.date(), // New York day: the settlements from 12 AM through 11 PM ET
  events: z.number().int().nonnegative(),
  netPct: z.number(),
});

const Book = z
  .strictObject({
    days: z.array(Day),
    summary: z.strictObject({
      netPct: z.number(),
      events: z.number().int().nonnegative(),
      meanPerEventPct: z.number().nullable(),
      ci95Pct: z.tuple([z.number(), z.number()]).nullable(),
      maxDrawdownPct: z.number().nonnegative(),
    }),
  })
  .superRefine((b, ctx) => {
    const dates = b.days.map((d) => d.date);
    if (!dates.every((d, i) => i === 0 || d > dates[i - 1]!))
      ctx.addIssue({ code: "custom", message: "days must be unique and in date order", path: ["days"] });
    const events = b.days.reduce((n, d) => n + d.events, 0);
    const net = b.days.reduce((n, d) => n + d.netPct, 0);
    if (events !== b.summary.events || Math.abs(net - b.summary.netPct) > 0.005)
      ctx.addIssue({ code: "custom", message: "summary must match the days", path: ["summary"] });
    if ((b.summary.meanPerEventPct === null) !== (events === 0))
      ctx.addIssue({ code: "custom", message: "mean per event is null exactly when there are no events", path: ["summary"] });
  });

const nyParts = new Intl.DateTimeFormat("en-CA", {
  timeZone: "America/New_York", year: "numeric", month: "2-digit", day: "2-digit", hour: "2-digit", hourCycle: "h23",
});
const nyPart = (t: string, type: "year" | "month" | "day" | "hour") => nyParts.formatToParts(new Date(t)).find((p) => p.type === type)!.value;
// The New York date ("2026-12-27") and hour (0-23) of an instant.
export const nyDate = (t: string) => `${nyPart(t, "year")}-${nyPart(t, "month")}-${nyPart(t, "day")}`;
export const nyHour = (t: string) => Number(nyPart(t, "hour"));

// Rebuilt a few minutes after every hourly settlement. Only settled events
// count: nothing open is ever shown, so the record never reveals a position.
// The last day may still be in progress (it ends with the 11 PM settlement).
export const Portfolio = z
  .strictObject({ ...base, settledThrough: time, live: Book, paper: Book })
  .superRefine((p, ctx) => {
    if (ms(p.settledThrough) % 3_600_000 !== 0)
      ctx.addIssue({ code: "custom", message: "settledThrough must be an hourly settlement", path: ["settledThrough"] });
    if (ms(p.settledThrough) > ms(p.generatedAt))
      ctx.addIssue({ code: "custom", message: "settledThrough can't be after generatedAt", path: ["settledThrough"] });
    const last = nyDate(p.settledThrough);
    for (const book of ["live", "paper"] as const)
      p[book].days.forEach((d, i) => {
        if (d.date > last)
          ctx.addIssue({ code: "custom", message: "no day after the last settlement", path: [book, "days", i] });
      });
  });

// Whether the record's last day is still in progress.
export const dayOpen = (p: Pick<Portfolio, "settledThrough">, date: string) =>
  date === nyDate(p.settledThrough) && nyHour(p.settledThrough) !== 23;

// Forecasts scored after settlement, in bins by the chance the model gave.
// For each bin: the mean chance given, how often it happened, and R's 95% range
// for that rate. The range is clustered by event: forecasts from the same hour
// move together, so it is wider than the count alone suggests.
export const Calibration = z
  .strictObject({
    ...base,
    forecasts: z.number().int().nonnegative(),
    events: z.number().int().nonnegative(), // settled hours behind the forecasts
    bins: z.array(z.strictObject({ forecast: prob, observed: prob, low: prob, high: prob, n: z.number().int().positive() })),
    coverage50: prob.nullable(), // how often settlement landed inside the 50% range
    coverage90: prob.nullable(),
  })
  .superRefine((c, ctx) => {
    if (c.bins.reduce((n, b) => n + b.n, 0) !== c.forecasts)
      ctx.addIssue({ code: "custom", message: "bin counts must add up to forecasts", path: ["bins"] });
    if (!rising(c.bins.map((b) => b.forecast)))
      ctx.addIssue({ code: "custom", message: "bins must be in order of forecast", path: ["bins"] });
    c.bins.forEach((b, i) => {
      if (!(b.low <= b.observed && b.observed <= b.high))
        ctx.addIssue({ code: "custom", message: "the range must contain the observed rate", path: ["bins", i] });
    });
    if ((c.events === 0) !== (c.forecasts === 0))
      ctx.addIssue({ code: "custom", message: "forecasts and events are zero together", path: ["events"] });
  });

export const Tick = z.strictObject({
  at: time,
  price: usd, // the middle of three exchanges' prices (the settlement index is never sent)
  change24hPct: z.number().nullable(),
});

// Every message the publisher sends has this shape. The Worker relays only
// messages that pass.
const published = [
  z.strictObject({ type: z.literal("forecast"), data: Forecast }),
  z.strictObject({ type: z.literal("tick"), data: Tick }),
  z.strictObject({ type: z.literal("history"), data: Price }),
  z.strictObject({ type: z.literal("signals"), data: Signals }),
] as const;
export const Envelope = z.discriminatedUnion("type", [...published]);

// The Worker's own time, sent first on every visitor connection. The page uses
// it to correct a visitor's wrong clock. Publishers can't send it.
export const Clock = z.strictObject({ type: z.literal("clock"), data: z.strictObject({ at: time }) });

// Everything a visitor's socket can receive.
export const ViewerMessage = z.discriminatedUnion("type", [...published, Clock]);

export type Envelope = z.infer<typeof Envelope>;
export type ViewerMessage = z.infer<typeof ViewerMessage>;
export type Forecast = z.infer<typeof Forecast>;
export type Price = z.infer<typeof Price>;
export type Signal = z.infer<typeof Signal>;
export type Signals = z.infer<typeof Signals>;
export type Book = z.infer<typeof Book>;
export type Portfolio = z.infer<typeof Portfolio>;
export type Calibration = z.infer<typeof Calibration>;
export type Tick = z.infer<typeof Tick>;

// The two daily files R uploads. scripts/export-schema.ts writes these as JSON Schema.
export const reportFiles = { portfolio: Portfolio, calibration: Calibration } as const;
