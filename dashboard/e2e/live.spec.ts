// The live site as Cloudflare will serve it: the built page and the relay on
// one address, with the stand-in publisher streaming into it. Serial, since
// the tests share one relay and one publisher.
import { expect, test, type Page } from "@playwright/test";
import { problems } from "./problems.ts";
import { publish } from "../scripts/live/publish.ts";
import { uploadReports } from "../scripts/live/reports.ts";
import { LIVE_STATE, LIVE_URL } from "./servers.ts";

test.describe.configure({ mode: "serial" });

const relay = `${LIVE_URL.replace(/^http/, "ws")}/publish`;
const token = process.env.E2E_PUBLISH_TOKEN!;
const start = () => publish({ url: relay, token, log: () => {} });
let publisher: { stop(): void } | undefined;

test.beforeAll(async () => {
  await uploadReports(Date.now(), { remote: false, persistTo: LIVE_STATE });
  publisher = start();
});
test.afterAll(() => publisher?.stop());

const badge = (page: Page) => page.locator("header [data-status]");
const price = (page: Page) => page.locator("header strong").first();

test("two visitors see the same messages as they arrive", async ({ browser }) => {
  const [a, b] = await Promise.all([0, 1].map(async () => (await browser.newContext()).newPage()));
  await Promise.all([a!.goto("/"), b!.goto("/")]);
  for (const p of [a!, b!]) await expect(badge(p)).toHaveAttribute("data-status", "live", { timeout: 15_000 });
  const first = await price(a!).textContent();
  await expect(price(a!)).not.toHaveText(first!, { timeout: 15_000 }); // a new tick, every 10 s
  await expect.poll(async () => (await price(a!).textContent()) === (await price(b!).textContent()), { timeout: 5_000 }).toBe(true);
});

test("the page has its security policy, and nothing on it breaks the policy", async ({ page }) => {
  const errors = problems(page);
  const res = await page.goto("/");
  expect(res!.headers()["content-security-policy"]).toContain("default-src 'none'");
  expect(res!.headers()["x-robots-tag"]).toBe("noindex, nofollow");
  await expect(badge(page)).toHaveAttribute("data-status", "live", { timeout: 15_000 });
  await expect(page.getByText(/Updated after every hourly settlement/)).toBeVisible(); // the reports, via /reports/
  await page.getByLabel(/Chart\. Use the left and right arrow keys/).focus(); // the readout positions itself with inline styles
  await page.keyboard.press("ArrowLeft");
  await expect(page.locator("section").nth(1).getByRole("status")).toBeVisible();
  for (let y = 0; y < 8; y++) await page.mouse.wheel(0, 800);
  expect(errors).toEqual([]);
});

test("the sample files aren't served by the live site", async ({ request }) => {
  expect((await request.get("/fixtures/index.json")).status()).toBe(404);
});

test("visitors see Delayed when the publisher stops, and Live when it comes back", async ({ page }) => {
  await page.goto("/");
  await expect(badge(page)).toHaveAttribute("data-status", "live", { timeout: 15_000 });
  publisher!.stop();
  await expect(badge(page)).toHaveAttribute("data-status", "stale", { timeout: 10_000 });
  await expect(page.getByText(/Forecast delayed/).first()).toBeVisible();
  publisher = start();
  await expect(badge(page)).toHaveAttribute("data-status", "live", { timeout: 10_000 });
});
