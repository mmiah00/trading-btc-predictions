import { useEffect, useState } from "react";

// The page clock: frozen at `frozenAt` in sample mode, otherwise ticking every
// second. Milestone 5 corrects it for a visitor's wrong clock using the
// publisher's timestamps.
export function useNow(frozenAt?: number, everyMs = 1000): number {
  const [now, setNow] = useState(() => Date.now());
  useEffect(() => {
    if (frozenAt !== undefined) return;
    const id = setInterval(() => setNow(Date.now()), everyMs);
    return () => clearInterval(id);
  }, [frozenAt, everyMs]);
  return frozenAt ?? now;
}
