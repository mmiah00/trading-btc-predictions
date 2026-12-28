// Checks one fixture file against the schema its name implies.
import { z } from "zod";
import { Calibration, Envelope, Portfolio } from "../src/data/schema.ts";

const Index = z.array(z.strictObject({ name: z.string(), label: z.string(), now: z.iso.datetime(), note: z.string() }));

export function schemaFor(path: string): z.ZodType {
  if (path === "index.json") return Index;
  if (path.endsWith("/live.json")) return z.array(Envelope).min(1);
  if (path.endsWith("/portfolio.json")) return Portfolio;
  if (path.endsWith("/calibration.json")) return Calibration;
  throw new Error(`no schema for ${path}`);
}

export function checkFixture(path: string, data: unknown): void {
  const r = schemaFor(path).safeParse(data);
  if (!r.success) throw new Error(`${path} fails the schema:\n${z.prettifyError(r.error)}`);
}
