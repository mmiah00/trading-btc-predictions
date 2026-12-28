// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from "@testing-library/react";
import { afterEach, describe, expect, it, vi } from "vitest";
import { ThemeToggle } from "../components/layout/ThemeToggle.tsx";
import { applyTheme, pickTheme, themeColor } from "./theme.ts";

afterEach(cleanup);

describe("pickTheme", () => {
  it("keeps the visitor's choice over the system setting", () => {
    expect(pickTheme("dark", true)).toBe("dark");
    expect(pickTheme("light", false)).toBe("light");
  });

  it("follows the system until a choice is made, and ignores junk", () => {
    expect(pickTheme(null, true)).toBe("light");
    expect(pickTheme(null, false)).toBe("dark");
    expect(pickTheme("purple", true)).toBe("light");
  });
});

describe("applyTheme", () => {
  it("sets the page's theme and the browser bar color", () => {
    document.head.innerHTML = '<meta name="theme-color" content="#000000">';
    applyTheme("light");
    expect(document.documentElement.dataset.theme).toBe("light");
    expect(document.querySelector('meta[name="theme-color"]')!.getAttribute("content")).toBe(themeColor.light);
    applyTheme("dark");
    expect(document.documentElement.dataset.theme).toBe("dark");
  });
});

describe("ThemeToggle", () => {
  it("shows the current theme as pressed and asks for the other", () => {
    const onChange = vi.fn();
    render(<ThemeToggle theme="dark" onChange={onChange} />);
    expect(screen.getByRole("button", { name: "Dark" }).getAttribute("aria-pressed")).toBe("true");
    expect(screen.getByRole("button", { name: "Light" }).getAttribute("aria-pressed")).toBe("false");
    fireEvent.click(screen.getByRole("button", { name: "Light" }));
    expect(onChange).toHaveBeenCalledWith("light");
  });
});
