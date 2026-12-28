// The page's security policy must allow exactly the inline script in index.html.
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";

const read = (path: string) => readFileSync(new URL(`../${path}`, import.meta.url), "utf8");

describe("public/_headers", () => {
  const headers = read("public/_headers");
  const csp = headers.match(/Content-Security-Policy: (.*)/)?.[1] ?? "";

  it("allows the inline theme script by its hash, and no other inline code", () => {
    const inline = [...read("index.html").matchAll(/<script(?![^>]*\bsrc=)[^>]*>([\s\S]*?)<\/script>/g)].map((m) => m[1]!);
    expect(inline).toHaveLength(1);
    const hash = `'sha256-${createHash("sha256").update(inline[0]!).digest("base64")}'`;
    expect(csp, "index.html's inline script changed: put its new hash in public/_headers").toContain(hash);
    expect(csp).not.toMatch(/unsafe-inline|unsafe-eval/);
  });

  it("keeps the page to its own address and out of search engines", () => {
    expect(csp).toMatch(/default-src 'none'/);
    expect(csp).toMatch(/connect-src 'self'/);
    expect(csp).toMatch(/frame-ancestors 'none'/);
    expect(headers).toMatch(/X-Robots-Tag: noindex, nofollow/);
  });
});
