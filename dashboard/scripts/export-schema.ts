// Exports the daily files' schemas as JSON Schema (draft 7) for R, which
// validates with jsonvalidate (engine = "ajv") before uploading.
// Run with `npm run schema`; a test fails if the files on disk are out of date.
// JSON Schema can't express the publishing rules in schema.ts (refinements),
// so R checks those itself.
import { mkdirSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { z } from "zod";
import { reportFiles } from "../src/data/schema.ts";

export const schemaDir = fileURLToPath(new URL("../../publisher/reports/schema/", import.meta.url));

export function exportSchemas(): Map<string, string> {
  const out = new Map<string, string>();
  for (const [name, schema] of Object.entries(reportFiles)) {
    const json = { title: `${name}.json (dashboard daily file)`, ...z.toJSONSchema(schema, { target: "draft-7" }) };
    out.set(`${name}.schema.json`, JSON.stringify(json, null, 2) + "\n");
  }
  return out;
}

if (import.meta.main) {
  mkdirSync(schemaDir, { recursive: true });
  for (const [file, text] of exportSchemas()) writeFileSync(schemaDir + file, text);
  console.log(`Wrote ${[...exportSchemas().keys()].join(", ")} to publisher/reports/schema`);
}
