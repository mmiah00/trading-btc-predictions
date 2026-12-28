// Writes the sample data to public/fixtures. Run with `npm run fixtures`.
import { mkdirSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join, relative } from "node:path";
import { fileURLToPath } from "node:url";
import { buildFixtures, format } from "./fixtures.ts";
import { checkFixture } from "./check.ts";

const dir = fileURLToPath(new URL("../public/fixtures/", import.meta.url));
const files = buildFixtures();
for (const [path, data] of files) checkFixture(path, data); // never write a file that fails the schema

// Rewrite in place and remove only leftovers. Deleting the whole folder makes a
// running dev server lose track of it and answer with the page instead.
for (const [path, data] of files) {
  const out = join(dir, path);
  mkdirSync(dirname(out), { recursive: true });
  writeFileSync(out, format(data) + "\n");
}
for (const entry of readdirSync(dir, { recursive: true, withFileTypes: true })) {
  const path = relative(dir, join(entry.parentPath, entry.name));
  if (entry.isFile() && !files.has(path)) rmSync(join(dir, path));
}
console.log(`Wrote ${files.size} files to public/fixtures`);
