// @vitest-environment jsdom
import { cleanup, render, screen } from "@testing-library/react";
import { afterEach, describe, expect, it } from "vitest";
import { buildFixtures } from "../../../scripts/fixtures.ts";
import { replay } from "../../data/live.ts";
import { SignalTable } from "./SignalTable.tsx";

afterEach(cleanup);

const files = buildFixtures();
const NOW = Date.parse("2026-12-27T15:41:30Z");
const signalsOf = (name: string) => replay(files.get(`${name}/live.json`) as unknown[]).signals!.signals;
const show = (name: string) => render(<SignalTable signals={signalsOf(name)} loading={false} error={null} now={NOW} />);

describe("SignalTable", () => {
  it("lists every settled signal, newest first, and compares wins with what the model expected", () => {
    const { container } = show("normal");
    const signals = signalsOf("normal");
    const rows = container.querySelectorAll("tbody tr");
    expect(rows).toHaveLength(signals.length);
    expect(container.querySelectorAll("li")).toHaveLength(signals.length);
    const cells = [...rows[0]!.querySelectorAll("td")].map((td) => td.textContent);
    expect(cells).toEqual(["10:00 AM ET", " Below $50,100", "30 min before", "51%", "$49,920.38", "Won"]);
    const expected = Math.round(signals.reduce((n, s) => n + s.modelProbability, 0));
    const won = signals.filter((s) => s.won).length;
    expect(container.querySelector("p")!.textContent).toBe(
      `${signals.length} signals settled in the last 24 hours. ${won} won; the model expected about ${expected}.`,
    );
  });

  it("names earlier days, so yesterday's 11 AM isn't mistaken for today's", () => {
    const { container } = show("normal");
    const last = [...container.querySelectorAll("tbody tr")].at(-1)!;
    expect(last.querySelector("td")!.textContent).toBe("Dec 26, 11:00 AM ET");
  });

  it("marks results by fill and word, not color alone", () => {
    const { container } = show("normal");
    for (const r of container.querySelectorAll("tbody [data-won]"))
      expect(r.textContent).toBe(r.getAttribute("data-won") === "true" ? "Won" : "Lost");
  });

  it("shows no strike or settlement value the publisher withheld", () => {
    const { container } = show("restricted");
    expect(container.textContent).not.toContain("$");
    expect(screen.queryByText("Settled at")).toBeNull();
    expect(screen.getByText(/Strike levels and settlement values are withheld/)).toBeTruthy();
  });

  it("says when there are none, and while loading or failed", () => {
    const { rerender } = show("fresh-start");
    expect(screen.getByText("No settled signals in the last 24 hours")).toBeTruthy();
    rerender(<SignalTable loading error={null} now={NOW} />);
    expect(screen.getByText("Loading the signals…")).toBeTruthy();
    rerender(<SignalTable loading={false} error={new Error("socket closed")} now={NOW} />);
    expect(screen.getByText("Couldn't load the signals: socket closed")).toBeTruthy();
  });
});
