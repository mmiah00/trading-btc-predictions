// How old each part of the page may get before it says so. The relay's watch
// (worker/watch.ts) uses the same limits, so its record of problems matches what
// visitors saw.
export const FORECAST_STALE_MS = 5_000; // the forecast comes every second; past this, "Delayed"
export const PRICE_DELAYED_MS = 60_000; // the price comes every 10 seconds; past this, "Price delayed"
// The record is rebuilt a few minutes after every hourly settlement; past this
// age an update has been missed, and the page says so.
export const PORTFOLIO_LATE_MS = 90 * 60_000;
// Rebuilt once a day after the New York day ends; past this age a run was missed.
export const CALIBRATION_LATE_MS = 30 * 3_600_000;
