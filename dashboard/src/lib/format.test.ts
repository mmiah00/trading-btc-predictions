import { describe, expect, it } from "vitest";
import { MINUS, ago, cents, clockET, countdown, hourET, money, percent, timeET } from "./format.ts";

describe("format", () => {
  it("uses a true minus sign for negatives", () => {
    expect(money(-5.21)).toBe(`${MINUS}$5.21`);
    expect(money(-1234.5, 0)).toBe(`${MINUS}$1,235`);
    expect(cents(-0.0207)).toBe(`${MINUS}2.07¢`);
    expect(percent(-0.084, 2)).toBe(`${MINUS}0.08%`);
  });

  it("shows a plus sign only when asked", () => {
    expect(money(6.59)).toBe("$6.59");
    expect(money(6.59, 2, true)).toBe("+$6.59");
    expect(cents(0.0249, true)).toBe("+2.49¢");
  });

  it("never shows a negative zero", () => {
    expect(money(-0.004)).toBe("$0.00");
    expect(money(-0.004, 2, true)).toBe("$0.00");
    expect(cents(-0.00001)).toBe("0.00¢");
    expect(percent(-0.01, 1)).toBe("0.0%");
  });

  it("groups thousands", () => {
    expect(money(49881.37)).toBe("$49,881.37");
  });

  it("shows New York time, across the daylight-saving change", () => {
    expect(timeET("2026-12-27T16:00:00Z")).toBe("11:00 AM ET");
    expect(timeET("2026-07-01T16:00:00Z")).toBe("12:00 PM ET");
    expect(clockET("2026-12-27T16:00:00Z")).toBe("11:00 AM");
    expect(hourET("2026-12-27T13:00:00Z")).toBe("8 AM");
  });

  it("counts down and says how long ago", () => {
    expect(countdown(18.5 * 60_000)).toBe("18:30");
    expect(countdown(-5)).toBe("0:00");
    expect(ago(4_000)).toBe("4 s ago");
    expect(ago(181_000)).toBe("3 min ago");
  });
});
