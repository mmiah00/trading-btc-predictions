import { useEffect, useLayoutEffect, useState } from "react";
import { flushSync } from "react-dom";

export type Theme = "dark" | "light";

// The same rule runs before the first paint, in the small script in index.html.
export const THEME_KEY = "theme";
export const themeColor: Record<Theme, string> = { dark: "#010207", light: "#f2eff6" };

// A choice the visitor made wins; until then, follow their system setting.
export function pickTheme(stored: string | null, prefersLight: boolean): Theme {
  return stored === "light" || stored === "dark" ? stored : prefersLight ? "light" : "dark";
}

function stored(): string | null {
  try {
    return localStorage.getItem(THEME_KEY);
  } catch {
    return null; // storage blocked: follow the system
  }
}

const systemLight = () => matchMedia("(prefers-color-scheme: light)");

export function applyTheme(t: Theme) {
  document.documentElement.dataset.theme = t;
  document.querySelector('meta[name="theme-color"]')?.setAttribute("content", themeColor[t]);
}

export function useTheme(): [Theme, (t: Theme) => void] {
  const [theme, setTheme] = useState<Theme>(() => pickTheme(stored(), systemLight().matches));

  // in case the early script didn't run
  // oxlint-disable-next-line react-hooks/exhaustive-deps
  useLayoutEffect(() => applyTheme(theme), []);

  useEffect(() => {
    const mq = systemLight();
    const follow = () => {
      if (stored() !== null) return;
      const t: Theme = mq.matches ? "light" : "dark";
      applyTheme(t);
      setTheme(t);
    };
    mq.addEventListener("change", follow);
    return () => mq.removeEventListener("change", follow);
  }, []);

  const choose = (t: Theme) => {
    try {
      localStorage.setItem(THEME_KEY, t);
    } catch {
      // storage blocked: the choice lasts for this visit
    }
    const swap = () => {
      applyTheme(t);
      flushSync(() => setTheme(t));
    };
    // cross-fade where the browser can, unless the visitor asked for less motion
    const calm = matchMedia("(prefers-reduced-motion: reduce)").matches;
    if (!calm && typeof document.startViewTransition === "function") document.startViewTransition(swap);
    else swap();
  };

  return [theme, choose];
}
