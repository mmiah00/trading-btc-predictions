import { useLayoutEffect, useRef, useState, type ReactNode } from "react";

type Size = { width: number; height: number };

const FALLBACK_WIDTH = 800; // before the first measurement, and in tests (no layout engine)

// Measures its own width and hands every chart the size to draw at, so charts
// redraw on resize and never guess.
export function ChartFrame({ height, children }: { height: (width: number) => number; children: (size: Size) => ReactNode }) {
  const ref = useRef<HTMLDivElement>(null);
  const [width, setWidth] = useState(0);

  useLayoutEffect(() => {
    const el = ref.current!;
    const measure = () => setWidth(Math.round(el.getBoundingClientRect().width));
    measure();
    if (typeof ResizeObserver === "undefined") return;
    const ro = new ResizeObserver(measure);
    ro.observe(el);
    return () => ro.disconnect();
  }, []);

  const w = width > 0 ? width : FALLBACK_WIDTH;
  const h = height(w);
  // The chart sits out of flow, so its first (stand-in) width can never stretch
  // the box being measured: the box takes the page's width and the chart follows.
  return (
    <div ref={ref} style={{ position: "relative", width: "100%", minWidth: 0, height: h }}>
      <div style={{ position: "absolute", inset: 0 }}>{children({ width: w, height: h })}</div>
    </div>
  );
}
