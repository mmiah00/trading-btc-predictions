import { useEffect, useState } from "react";

// The page clock. Frozen at `frozenAt` in sample mode; otherwise it ticks
// every second, corrected by `offsetMs` (this computer's clock minus the
// relay's), so a visitor with a wrong clock still sees the right ages.
export function useNow({ frozenAt, offsetMs = 0, everyMs = 1000 }: { frozenAt?: number; offsetMs?: number; everyMs?: number } = {}): number {
  const [now, setNow] = useState(() => Date.now());
  useEffect(() => {
    if (frozenAt !== undefined) return;
    const id = setInterval(() => setNow(Date.now()), everyMs);
    return () => clearInterval(id);
  }, [frozenAt, everyMs]);
  return frozenAt ?? now - offsetMs;
}
