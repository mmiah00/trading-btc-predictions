// The live page state: socket messages from the relay, folded by `reduce`
// (the same function the sample replay uses), plus the connection's state.
import { useEffect, useMemo, useState } from "react";
import { initialFeed, openFeed, type FeedState } from "./feed.ts";
import { emptyLive, reduce, type Live } from "./live.ts";

export type LiveFeed = { live: Live; feed: FeedState; online: boolean };

export function useLiveFeed(url: string): LiveFeed {
  const [data, setData] = useState<Live>(emptyLive);
  const [feed, setFeed] = useState<FeedState>(initialFeed);
  const [online, setOnline] = useState(() => navigator.onLine);

  useEffect(() => {
    const f = openFeed(url, { onMessage: (m) => setData((s) => reduce(s, m)), onState: setFeed });
    const back = () => {
      setOnline(true);
      f.wake();
    };
    const gone = () => setOnline(false);
    const shown = () => {
      if (document.visibilityState === "visible") f.wake();
    };
    window.addEventListener("online", back);
    window.addEventListener("offline", gone);
    document.addEventListener("visibilitychange", shown);
    return () => {
      f.stop();
      window.removeEventListener("online", back);
      window.removeEventListener("offline", gone);
      document.removeEventListener("visibilitychange", shown);
    };
  }, [url]);

  const connected = feed.phase === "open";
  const live = useMemo(() => ({ ...data, connected }), [data, connected]);
  return { live, feed, online };
}
