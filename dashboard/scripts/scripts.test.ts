import { readFileSync } from "node:fs";
import { Ajv } from "ajv";
import addFormats from "ajv-formats";
import { describe, expect, it } from "vitest";
import { exportSchemas, schemaDir } from "./export-schema.ts";
import { buildFixtures, format } from "./fixtures.ts";

const fixtures = new URL("../public/fixtures/", import.meta.url);

describe("generated files are up to date", () => {
  it.each([...buildFixtures()].map(([path, data]) => [path, data] as const))(
    "public/fixtures/%s (run `npm run fixtures`)",
    (path, data) => {
      expect(readFileSync(new URL(path, fixtures), "utf8")).toBe(format(data) + "\n");
    },
  );

  it.each([...exportSchemas()])("publisher/reports/schema/%s (run `npm run schema`)", (file, text) => {
    expect(readFileSync(schemaDir + file, "utf8")).toBe(text);
  });
});

// R validates the daily files with ajv through jsonvalidate, so check that the
// exported JSON Schema agrees with Zod on the sample files.
describe("exported JSON Schema", () => {
  const ajv = new Ajv({ allErrors: true, strict: true });
  addFormats.default(ajv);
  const validators = Object.fromEntries(
    [...exportSchemas()].map(([file, text]) => [file.replace(".schema.json", ""), ajv.compile(JSON.parse(text))]),
  );

  it.each(["portfolio", "calibration"])("accepts every %s sample", (name) => {
    for (const [path, data] of buildFixtures())
      if (path.endsWith(`/${name}.json`)) expect(validators[name]!(data), JSON.stringify(validators[name]!.errors)).toBe(true);
  });

  it("rejects extra fields and local times", () => {
    const p = structuredClone(buildFixtures().get("normal/portfolio.json")) as Record<string, unknown> & {
      paper: { summary: Record<string, unknown> };
    };
    expect(validators.portfolio!({ ...p, ask: 1 })).toBe(false);
    p.paper.summary.fill_price = 1;
    expect(validators.portfolio!(p)).toBe(false);
    const c = buildFixtures().get("normal/calibration.json") as Record<string, unknown>;
    expect(validators.calibration!({ ...c, generatedAt: "2026-12-27T00:12:00-05:00" })).toBe(false);
  });
});
