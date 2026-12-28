// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from "@testing-library/react";
import { afterEach, describe, expect, it } from "vitest";
import { buildFixtures } from "../../../scripts/fixtures.ts";
import { Calibration } from "../../data/schema.ts";
import { CalibrationSection } from "./CalibrationSection.tsx";
import { dotRadius } from "./bins.ts";

afterEach(cleanup);

const files = buildFixtures();
const NOW = Date.parse("2026-12-27T15:41:30Z");
const load = (name: string) => Calibration.parse(files.get(`${name}/calibration.json`));
const show = (name: string, now = NOW) => render(<CalibrationSection calibration={load(name)} error={null} now={now} />);

describe("CalibrationSection", () => {
  it("draws one focusable dot per bin, each with its range in words", () => {
    const { container } = show("normal");
    const bins = [...container.querySelectorAll<SVGGElement>('[data-role="bin"]')];
    expect(bins).toHaveLength(10);
    for (const b of bins) {
      expect(b.getAttribute("tabindex")).toBe("0");
      expect(b.getAttribute("aria-label")).toMatch(/^Model said \d+%: happened [\d.]+%\. 95% range \d+% to \d+% · [\d,]+ forecasts\.$/);
    }
    fireEvent.focus(bins[6]!);
    expect(screen.getByRole("status").textContent).toBe("Model said 65%: happened 67.2%95% range 46% to 83% · 152 forecasts");
    expect(screen.getByText("Honest: said = happened")).toBeTruthy();
  });

  it("says how often the fan's two ranges held, against what they promise", () => {
    show("normal");
    expect(screen.getByText("The 50% range (the fan's darker band)").closest("div")!.textContent).toContain("48.7% of settlements landed inside · aim 50%");
    expect(screen.getByText("The 90% range (the lighter band)").closest("div")!.textContent).toContain("88.4% of settlements landed inside · aim 90%");
    expect(screen.getByText(/2,645 forecasts over 378 settled hours/)).toBeTruthy();
    expect(screen.getByText("Updated once a day · last Dec 27, 12:12 AM ET")).toBeTruthy();
  });

  it("repeats every bin in the numbers table", () => {
    const { container } = show("normal");
    const rows = container.querySelectorAll("details tbody tr");
    expect(rows).toHaveLength(10);
    expect(rows[0]!.textContent).toBe("5%8.3%3% to 19%340");
  });

  it("says when there is nothing to score yet", () => {
    const { container } = show("fresh-start");
    expect(screen.getByText("No settled forecasts yet")).toBeTruthy();
    expect(container.querySelector("svg")).toBeNull();
  });

  it("says when the daily update is late", () => {
    show("normal", Date.parse("2026-12-28T15:00:00Z"));
    expect(screen.getByText("Update late.").closest("p")!.textContent).toBe("Update late. The last daily update ran 34 h ago.");
  });

  it("sizes dots by area, never below 8px across", () => {
    expect(dotRadius(400, 400)).toBe(12);
    expect(dotRadius(100, 400)).toBe(6);
    expect(dotRadius(1, 400)).toBe(4);
  });
});
