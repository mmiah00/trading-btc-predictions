import type { Page } from "@playwright/test";

// Console errors and warnings, and uncaught exceptions, from a page. The test
// browser's own graphics-driver notes ("GL Driver Message") aren't the page's.
export function problems(page: Page): string[] {
  const out: string[] = [];
  page.on("console", (m) => {
    if ((m.type() === "error" || m.type() === "warning") && !m.text().includes("GL Driver Message")) out.push(m.text());
  });
  page.on("pageerror", (e) => out.push(e.message));
  return out;
}
