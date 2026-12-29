// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen, within } from "@testing-library/react";
import { afterEach, describe, expect, it } from "vitest";
import { buildFixtures, scenarios } from "../../../scripts/fixtures.ts";
import { replay } from "../../data/live.ts";
import { deriveStatus } from "../../lib/status.ts";
import { MarketSection } from "./MarketSection.tsx";

afterEach(cleanup);

const files = buildFixtures();

function show(name: string) {
  const s = scenarios.find((x) => x.name === name)!;
  const live = { ...replay(files.get(`${name}/live.json`) as unknown[]), connected: true };
  const now = Date.parse(s.now);
  const status = deriveStatus(live.forecast, now, true);
  const view = render(<MarketSection live={live} now={now} status={status} />);
  return { ...view, live, status };
}

const outcomes = (c: HTMLElement) => c.querySelectorAll('[data-role="outcome"]');
const markers = (c: HTMLElement) => [...c.querySelectorAll<SVGGElement>('[data-layer="signals"] g[role="img"]')];

describe("MarketSection", () => {
  it("draws the price, the fan and the 50 outcomes when live", () => {
    const { container, status } = show("normal");
    expect(status).toBe("live");
    expect(outcomes(container)).toHaveLength(50);
    expect(container.querySelectorAll('[data-layer="fan"] path')).toHaveLength(2);
    expect(container.querySelector('[data-layer="price"]')!.getAttribute("d")).toMatch(/^M[\d.]+,[\d.]+L/);
    expect(container.querySelector("[data-mode]")).toBeNull();
  });

  it("labels every signal in words, and keeps each one reachable by keyboard", () => {
    const { container, live } = show("normal");
    const ms = markers(container);
    expect(ms.length).toBeGreaterThan(0);
    expect(ms.length).toBeLessThanOrEqual(live.signals!.signals.length);
    for (const m of ms) {
      expect(m.getAttribute("tabindex")).toBe("0");
      expect(m.getAttribute("aria-label")).toMatch(/^Bet (above|below) \$[\d,]+: (won|lost)\. /);
    }
    fireEvent.focus(ms[0]!);
    expect(screen.getByRole("status").textContent).toContain(ms[0]!.getAttribute("aria-label")!.split(".")[0]);
  });

  it("never shows a strike or a settlement value the publisher left out", () => {
    const { container } = show("restricted");
    const ms = markers(container);
    expect(ms.length).toBeGreaterThan(0);
    for (const m of ms) expect(m.getAttribute("aria-label")).toMatch(/^Bet (above|below): (won|lost)\. [^$]*$/);
    const table = within(container.querySelector("details")!);
    expect(table.queryByText(/settled at \$/)).toBeNull();
  });

  it("moves the level and the chance together", () => {
    const { container, live } = show("normal");
    const slider = screen.getByRole("slider", { name: "Pick a price level" }) as HTMLInputElement;
    const q = live.forecast!.quantiles!;
    fireEvent.change(slider, { target: { value: slider.max } });
    expect(Number(slider.value)).toBeGreaterThan(q[49]!);
    expect(screen.getByText("less than 1%")).toBeTruthy();
    expect(container.querySelectorAll('[data-role="outcome"][data-above="true"]')).toHaveLength(0);

    fireEvent.change(slider, { target: { value: slider.min } });
    expect(screen.getByText("more than 99%")).toBeTruthy();
    expect(container.querySelectorAll('[data-role="outcome"][data-above="true"]')).toHaveLength(50);
    expect(container.querySelector('[data-layer="level"] text')!.textContent).toContain("more than 99% above");
  });

  it("greys the forecast when it is late and says so", () => {
    const { container, status } = show("stale");
    expect(status).toBe("stale");
    expect(container.querySelector('[data-layer="fan"]')!.getAttribute("data-dim")).toBe("true");
    expect(container.querySelector('[data-mode="grey"]')!.textContent).toMatch(/^Delayed\. The last forecast arrived \d+ (s|min) ago\.$/);
    expect((screen.getByRole("slider") as HTMLInputElement).disabled).toBe(true);
    expect(container.querySelector('[data-layer="level"] text')!.textContent).not.toContain("above");
  });

  it.each([
    ["halted", /Trading is halted/],
    ["off", /offline/],
    ["waiting", /Waiting for the next hour/],
  ])("hides the forecast when %s", (name, note) => {
    const { container } = show(name);
    expect(outcomes(container)).toHaveLength(0);
    expect(container.querySelector('[data-layer="fan"]')).toBeNull();
    expect(container.querySelector('[data-layer="level"]')).toBeNull();
    expect(screen.queryByRole("slider")).toBeNull();
    expect(container.querySelector('[data-mode="hidden"]')!.textContent).toMatch(note);
    expect(container.querySelector('[data-layer="price"]')!.getAttribute("d")).not.toBe("");
    expect(container.querySelector("details")!.textContent).not.toContain("Chance below");
  });

  it("changes how much history it shows", () => {
    const { container } = show("normal");
    const before = markers(container).length;
    fireEvent.click(screen.getByRole("button", { name: "3 hours" }));
    expect(screen.getByRole("button", { name: "3 hours" }).getAttribute("aria-pressed")).toBe("true");
    expect(screen.getByText("Past 3 hours")).toBeTruthy();
    expect(markers(container).length).toBeLessThanOrEqual(before);
  });

  it("zooms in on the next hour: half an hour of history, a finer scale, minute ticks and finer numbers", () => {
    const { container } = show("normal");
    const priceTicks = () =>
      [...container.querySelectorAll('svg text[dominant-baseline="middle"]')].map((t) => Number(t.textContent!.replace(/[$,]/g, "")));
    const before = priceTicks();
    fireEvent.click(screen.getByRole("button", { name: "Next hour" }));
    expect(screen.getByRole("button", { name: "Next hour" }).getAttribute("aria-pressed")).toBe("true");
    expect(screen.getByText("Past 30 min")).toBeTruthy();
    const after = priceTicks();
    expect(after[1]! - after[0]!).toBeLessThan(before[1]! - before[0]!);
    expect(outcomes(container)).toHaveLength(50);
    expect(container.querySelectorAll('[data-layer="fan"] path')).toHaveLength(2);
    expect([...container.querySelectorAll("svg text")].some((t) => /^\d{1,2}:\d{2}$/.test(t.textContent!))).toBe(true);
    const table = within(container.querySelector("details")!);
    expect(table.getByText("Forecast ranges by time (ET)")).toBeTruthy();
    expect(table.getByText("Price every 5 minutes")).toBeTruthy();

    // the slider's far ends sit off the zoomed scale, so the level is marked at the edge
    const slider = screen.getByRole("slider", { name: "Pick a price level" }) as HTMLInputElement;
    fireEvent.change(slider, { target: { value: slider.max } });
    expect(container.querySelector('[data-layer="level"]')).toBeNull();
    expect(container.querySelector('[data-layer="level-off"]')!.textContent).toMatch(/^\u2191 \$[\d,]+ · less than 1% above$/);
    fireEvent.change(slider, { target: { value: slider.min } });
    expect(container.querySelector('[data-layer="level-off"]')!.textContent).toMatch(/^\u2193 \$[\d,]+ · more than 99% above$/);

    fireEvent.click(screen.getByRole("button", { name: "12 hours" }));
    expect(priceTicks()).toEqual(before);
    expect(within(container.querySelector("details")!).queryByText("Forecast ranges by time (ET)")).toBeNull();
  });

  it("reads the chart with the arrow keys", () => {
    const { container } = show("normal");
    const pad = container.querySelector<SVGRectElement>('rect[tabindex="0"]')!;
    fireEvent.focus(pad);
    const latest = screen.getByRole("status").textContent;
    expect(latest).toMatch(/^\$[\d,]+/);
    fireEvent.keyDown(pad, { key: "ArrowRight" });
    expect(screen.getByRole("status").textContent).toContain("half of outcomes");
    fireEvent.keyDown(pad, { key: "End" });
    expect(screen.getByRole("status").textContent).toContain("at settlement");
    fireEvent.keyDown(pad, { key: "Home" });
    expect(screen.getByRole("status").textContent).not.toBe(latest);
    fireEvent.blur(pad);
    expect(screen.queryByRole("status")).toBeNull();
  });
});
