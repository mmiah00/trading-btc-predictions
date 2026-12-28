// Checks what the real publishers write against the page's own data contract, so the R and C++ tests use the same
// schema the Worker and the page do (milestone 7).
//   node scripts/check-publisher.ts portfolio FILE      a report file from publisher/reports.R
//   node scripts/check-publisher.ts calibration FILE
//   node scripts/check-publisher.ts signals FILE        publisher/reports.R's signals.json
//   node scripts/check-publisher.ts messages FILE       the C++ publisher's --print output: one message per line
// Exits 1 and says why when anything fails.
import { readFileSync } from "node:fs";
import { z } from "zod";
import { Calibration, Envelope, Portfolio, Signals } from "../src/data/schema.ts";

const kinds: Record<string, z.ZodType> = { portfolio: Portfolio, calibration: Calibration, signals: Signals, messages: Envelope };

const [kind = "", file = ""] = process.argv.slice(2);
const schema = kinds[kind];
if (!schema || !file) {
  console.error(`usage: node scripts/check-publisher.ts ${Object.keys(kinds).join("|")} FILE`);
  process.exit(2);
}
const text = readFileSync(file, "utf8");
const items = kind === "messages" ? text.split("\n").filter((l) => l.trim()) : [text];
const counts: Record<string, number> = {};
let bad = 0;
items.forEach((item, i) => {
  const r = schema.safeParse(JSON.parse(item));
  if (r.success) {
    const type = kind === "messages" ? (r.data as Envelope).type : kind;
    counts[type] = (counts[type] ?? 0) + 1;
  } else if (++bad <= 5) {
    console.error(`${kind === "messages" ? `line ${i + 1}` : file} fails the data contract:\n${z.prettifyError(r.error)}`);
  }
});
if (bad) {
  console.error(`${bad} of ${items.length} failed.`);
  process.exit(1);
}
if (!items.length) {
  console.error(`${file} is empty.`);
  process.exit(1);
}
console.log(`ok: ${Object.entries(counts).map(([k, n]) => `${n} ${k}`).join(", ")}`);
