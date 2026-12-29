// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from "@testing-library/react";
import { afterEach, describe, expect, it } from "vitest";
import { buildFixtures } from "../../../scripts/fixtures.ts";
import { Portfolio } from "../../data/schema.ts";
import { PortfolioSection } from "./PortfolioSection.tsx";

afterEach(cleanup);

const files = buildFixtures();
const NOW = Date.parse("2026-12-27T15:41:30Z"); // the sample states' moment: 10:41 AM ET
const load = (name: string) => Portfolio.parse(files.get(`${name}/portfolio.json`));
const show = (name: string, now = NOW) => render(<PortfolioSection portfolio={load(name)} error={null} now={now} />);
const tab = (name: string) => screen.getByRole("button", { name });
const stat = (label: string) => screen.getByText(label).closest("div")!.textContent;

describe("PortfolioSection", () => {
  it("opens on the live record with the report's four numbers", () => {
    show("normal");
    expect(tab("Live trading").getAttribute("aria-pressed")).toBe("true");
    expect(stat("Net result after fees")).toContain("−32.11%");
    expect(stat("Hourly events traded")).toContain("468");
    expect(stat("Average per event")).toContain("−0.07%");
    expect(stat("Average per event")).toContain("95% range −0.23% to +0.09%");
    expect(stat("Average per event")).toContain("Not yet clearly different from zero");
    expect(stat("Largest fall from a peak")).toContain("39.95%");
    expect(screen.queryByText(/hypothetical performance/)).toBeNull();
  });

  it("draws the running total, break-even and the largest fall, with a row per day", () => {
    const { container } = show("normal");
    expect(container.querySelector('[data-layer="total"]')!.getAttribute("d")).toMatch(/^M[\d.]+,[\d.]+L/);
    expect(container.querySelector('[data-layer="fall"]')!.textContent).toBe("Largest fall from a peak: 39.95%");
    expect(screen.getByText("Break-even 0%")).toBeTruthy();
    expect(container.querySelectorAll("details tbody tr")).toHaveLength(39);
    expect(container.querySelector("details tbody tr")!.textContent).toMatch(/^Dec 27 \(so far\)/);
  });

  it("updates after every settlement, with today drawn as unfinished", () => {
    const { container } = show("normal");
    expect(screen.getByText("Updated after every hourly settlement · through 10:00 AM ET")).toBeTruthy();
    expect(screen.getByText(/to Dec 27 \(so far\)/)).toBeTruthy();
    expect(container.querySelector('[data-layer="open"]')).not.toBeNull();
    expect(screen.getByText("−32.11% so far")).toBeTruthy();
  });

  it("draws a finished day solid once its 11 PM settlement is in", () => {
    const p = load("normal");
    p.settledThrough = "2026-12-28T04:00:00Z"; // 11 PM ET on Dec 27
    p.generatedAt = "2026-12-28T04:04:00Z";
    const { container } = render(<PortfolioSection portfolio={p} error={null} now={Date.parse("2026-12-28T04:30:00Z")} />);
    expect(container.querySelector('[data-layer="open"]')).toBeNull();
    expect(container.querySelector("details tbody tr")!.textContent).toMatch(/^Dec 27[^(]/);
  });

  it("says when the hourly update is late", () => {
    show("report-late");
    expect(screen.getByText("Update late.").closest("p")!.textContent).toBe(
      "Update late. The last one ran 4 h ago, through the 7:00 AM ET settlement.",
    );
  });

  it("shows the paper record with the hypothetical-results notice", () => {
    show("normal");
    fireEvent.click(tab("Paper trading"));
    expect(tab("Paper trading").getAttribute("aria-pressed")).toBe("true");
    expect(screen.getByText(/hypothetical performance results that have certain inherent limitations/)).toBeTruthy();
    expect(stat("Net result after fees")).toContain("+49.47%");
  });

  it("says there are no live trades yet instead of showing zeros", () => {
    const { container } = show("no-trades");
    expect(screen.getByText("No live trades yet")).toBeTruthy();
    expect(container.textContent).not.toMatch(/\$|0\.00%|None yet/);
    expect(container.querySelector("svg")).toBeNull();
    fireEvent.click(screen.getByRole("button", { name: "See paper trading" }));
    expect(tab("Paper trading").getAttribute("aria-pressed")).toBe("true");
    expect(stat("Hourly events traded")).toContain("722");
  });

  it("reads each day with the arrow keys", () => {
    const { container } = show("normal");
    const pad = container.querySelector<SVGRectElement>('rect[tabindex="0"]')!;
    fireEvent.focus(pad);
    expect(screen.getByRole("status").textContent).toContain("after Sun, Dec 27, so far");
    expect(screen.getByRole("status").textContent).toContain("−32.11% in total");
    expect(screen.getByRole("status").textContent).toContain("+1.05% that day so far");
    fireEvent.keyDown(pad, { key: "ArrowLeft" });
    expect(screen.getByRole("status").textContent).toContain("after Sat, Dec 26");
    expect(screen.getByRole("status").textContent).not.toContain("so far");
    fireEvent.keyDown(pad, { key: "Home" });
    expect(screen.getByRole("status").textContent).toContain("after Thu, Nov 19");
    fireEvent.blur(pad);
    expect(screen.queryByRole("status")).toBeNull();
  });

  it("says when the record is loading or failed", () => {
    const { rerender } = render(<PortfolioSection error={null} now={NOW} />);
    expect(screen.getByText("Loading the record…")).toBeTruthy();
    rerender(<PortfolioSection error={new Error("not a JSON file")} now={NOW} />);
    expect(screen.getByText("Couldn't load the record: not a JSON file")).toBeTruthy();
  });
});
