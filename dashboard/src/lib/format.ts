// Display formatting. Negative amounts use a true minus sign (−), not a hyphen.
// Times are shown in New York time, since Kalshi's hourly events are defined there.
export const MINUS = "\u2212";

const dollars = (digits: number) =>
  new Intl.NumberFormat("en-US", { style: "currency", currency: "USD", minimumFractionDigits: digits, maximumFractionDigits: digits });
const usd0 = dollars(0), usd2 = dollars(2);

const sign = (v: number, text: string, plus: boolean) => (v < 0 ? MINUS : plus && v > 0 ? "+" : "") + text;
const clean = (v: number, digits: number) => (Math.abs(v) < 0.5 * 10 ** -digits ? 0 : v); // no "−$0.00"

export function money(v: number, digits = 2, plus = false): string {
  const x = clean(v, digits);
  return sign(x, (digits === 0 ? usd0 : digits === 2 ? usd2 : dollars(digits)).format(Math.abs(x)), plus);
}

export function cents(v: number, plus = false): string {
  const x = clean(v * 100, 2);
  return sign(x, `${Math.abs(x).toFixed(2)}¢`, plus);
}

export function percent(v: number, digits = 1, plus = false): string {
  const x = clean(v, digits);
  return sign(x, `${Math.abs(x).toFixed(digits)}%`, plus);
}

const nyTime = new Intl.DateTimeFormat("en-US", { hour: "numeric", minute: "2-digit", timeZone: "America/New_York" });
const nyDay = new Intl.DateTimeFormat("en-US", { month: "short", day: "numeric", timeZone: "America/New_York" });

export const timeET = (t: number | string) => `${nyTime.format(new Date(t))} ET`;
export const clockET = (t: number | string) => nyTime.format(new Date(t)); // "11:00 AM", for axes
export const minuteET = (t: number | string) => clockET(t).replace(/\s*[AP]M$/, ""); // "4:10", for minute ticks
const nyHour = new Intl.DateTimeFormat("en-US", { hour: "numeric", timeZone: "America/New_York" });
export const hourET = (t: number | string) => nyHour.format(new Date(t)); // "8 AM", for hour ticks
export const dayET = (t: number | string) => nyDay.format(new Date(t));

// Report days are calendar dates ("2026-12-26"), not instants: read and shown in
// UTC, so they never slip a day in any time zone.
const utcDay = new Intl.DateTimeFormat("en-US", { month: "short", day: "numeric", timeZone: "UTC" });
const utcDayLong = new Intl.DateTimeFormat("en-US", { weekday: "short", month: "short", day: "numeric", timeZone: "UTC" });
export const dateTime = (date: string) => Date.parse(`${date}T00:00:00Z`);
export const dateLabel = (t: number) => utcDay.format(new Date(t)); // "Dec 26"
export const dateLong = (t: number) => utcDayLong.format(new Date(t)); // "Sat, Dec 26"

export function countdown(ms: number): string {
  const s = Math.max(0, Math.floor(ms / 1000));
  return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`;
}

export function ago(ms: number): string {
  const s = Math.max(0, Math.round(ms / 1000));
  if (s < 60) return `${s} s ago`;
  const m = Math.round(s / 60);
  return m < 60 ? `${m} min ago` : `${Math.round(m / 60)} h ago`;
}
