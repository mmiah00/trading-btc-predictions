// The sample site: every page state at phone and desktop widths, the theme
// switch, and keyboard use of the chart and the slider.
import { readFileSync } from "node:fs";
import { expect, test } from "@playwright/test";
import { problems } from "./problems.ts";

const states = JSON.parse(readFileSync(new URL("../public/fixtures/index.json", import.meta.url), "utf8")) as { name: string }[];

for (const width of [390, 1440]) {
  for (const { name } of states) {
    test(`${name} at ${width} px loads cleanly`, async ({ page }) => {
      const errors = problems(page);
      await page.setViewportSize({ width, height: 900 });
      await page.goto(`/?state=${name}`, { waitUntil: "networkidle" });
      for (let y = 0; y < 8; y++) {
        await page.mouse.wheel(0, 800);
        await page.waitForTimeout(40);
      }
      expect(await page.evaluate(() => document.documentElement.scrollWidth), "wider than the screen").toBeLessThanOrEqual(width);
      await expect(page.getByText(/Loading the|Couldn't load/)).toHaveCount(0);
      expect(errors).toEqual([]);
    });
  }
}

for (const width of [390, 1440]) {
  test(`"Next hour" zooms in without spilling at ${width} px, and the tab says sample data`, async ({ page }) => {
    const errors = problems(page);
    await page.setViewportSize({ width, height: 900 });
    await page.goto("/?state=normal", { waitUntil: "networkidle" });
    await expect(page).toHaveTitle("Where BTC (sample data)");
    const chart = page.getByRole("region", { name: /Price, signals/ });
    await chart.getByRole("button", { name: "Next hour" }).click();
    await expect(chart.getByRole("button", { name: "Next hour" })).toHaveAttribute("aria-pressed", "true");
    await expect(chart.getByText(/^(Past )?30 min$/)).toBeVisible();
    expect(await page.evaluate(() => document.documentElement.scrollWidth), "wider than the screen").toBeLessThanOrEqual(width);
    expect(errors).toEqual([]);
  });
}

test("the stale state says the forecast is delayed", async ({ page }) => {
  await page.goto("/?state=stale");
  await expect(page.locator("header [data-status]")).toHaveAttribute("data-status", "stale");
  await expect(page.getByText("Forecast delayed. Last update 3 min ago.")).toBeVisible();
});

test.describe("themes", () => {
  test.use({ colorScheme: "dark" });

  test("follow the system, then the visitor's choice, which survives a reload", async ({ page }) => {
    await page.goto("/");
    const theme = () => page.evaluate(() => document.documentElement.dataset.theme);
    expect(await theme()).toBe("dark");
    await page.getByRole("button", { name: "Light" }).click();
    await expect.poll(theme).toBe("light"); // after a short cross-fade
    await page.reload();
    expect(await theme()).toBe("light");
    await expect(page.getByRole("button", { name: "Light" })).toHaveAttribute("aria-pressed", "true");
  });
});

test.describe("keyboard", () => {
  test("the arrow keys read the price chart", async ({ page }) => {
    await page.goto("/");
    const chart = page.getByLabel(/Chart\. Use the left and right arrow keys/);
    await chart.focus();
    await page.keyboard.press("Home");
    const tip = page.locator("section").nth(1).getByRole("status");
    await expect(tip).toContainText(/\$\d{2},\d{3}/);
    const first = await tip.textContent();
    await page.keyboard.press("ArrowRight");
    await expect(tip).not.toHaveText(first!);
  });

  test("the slider changes the level and its chance", async ({ page }) => {
    await page.goto("/");
    const slider = page.getByRole("slider");
    const before = await slider.getAttribute("aria-valuetext");
    await slider.focus();
    await page.keyboard.press("ArrowRight");
    await expect(slider).not.toHaveAttribute("aria-valuetext", before!);
    await expect(page.getByText(/Chance of settling above/)).toContainText(/\d+%|less than|more than/);
  });

  test("Tab reaches the theme switch, the chart and the slider", async ({ page }) => {
    await page.goto("/");
    const seen = new Set<string>();
    for (let i = 0; i < 80; i++) {
      await page.keyboard.press("Tab");
      seen.add(await page.evaluate(() => document.activeElement?.getAttribute("aria-label") ?? document.activeElement?.getAttribute("type") ?? ""));
    }
    expect([...seen]).toEqual(expect.arrayContaining(["Light", "Dark", "range"]));
    expect([...seen].some((s) => s.startsWith("Chart."))).toBe(true);
  });
});
