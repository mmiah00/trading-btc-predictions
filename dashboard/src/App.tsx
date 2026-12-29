// Picks what feeds the page. A normal build runs on the sample files in
// public/fixtures, with a picker for each page state. A build with
// VITE_FEED=live (`npm run live` locally, and the deployed site) connects to
// the relay at /live and reads the report files from /reports/.
import { useEffect, useState, type ReactNode } from "react";
import { LiquidMetal } from "./components/background/LiquidMetal.tsx";
import { StatePicker } from "./components/dev/StatePicker.tsx";
import { ThemeToggle } from "./components/layout/ThemeToggle.tsx";
import { feedUrl } from "./data/feed.ts";
import { useLiveFeed } from "./data/useLiveFeed.ts";
import { useReport } from "./data/useReport.ts";
import { fixturesBase, useSampleLive, useSampleStates } from "./data/useSample.ts";
import { deriveStatus, liveBadge, statusDetail, UNAVAILABLE_AFTER, type Badge } from "./lib/status.ts";
import { useTheme } from "./lib/theme.ts";
import { useNow } from "./lib/useNow.ts";
import { Page } from "./Page.tsx";

const LIVE = import.meta.env.VITE_FEED === "live";
const REPORTS = `${import.meta.env.BASE_URL}reports/`;

// The browser tab says "sample data" only while the page shows it.
const pageTitle = (sample: boolean) => (sample ? "Where BTC (sample data)" : "Where BTC");
function usePageTitle(sample: boolean) {
  useEffect(() => { document.title = pageTitle(sample); }, [sample]);
}

export default function App() {
  const [theme, setTheme] = useTheme();
  const actions = <ThemeToggle theme={theme} onChange={setTheme} />;
  return (
    <>
      <LiquidMetal light={theme === "light"} />
      {LIVE ? <LiveApp actions={actions} /> : <SampleApp actions={actions} />}
    </>
  );
}

function LiveApp({ actions }: { actions: ReactNode }) {
  const [url] = useState(() => feedUrl(`${import.meta.env.BASE_URL}live`, location.href));
  const { live, feed, online } = useLiveFeed(url);
  const now = useNow({ offsetMs: feed.offsetMs });
  const portfolio = useReport("portfolio", REPORTS);
  const calibration = useReport("calibration", REPORTS);
  const f = live.forecast;
  usePageTitle(f?.isSample === true); // real until a forecast says otherwise
  const unavailable = !feed.opened && feed.failures >= UNAVAILABLE_AFTER;
  return (
    <Page
      badge={liveBadge(feed, online, f, now)}
      actions={actions}
      live={feed.opened ? live : undefined}
      liveError={unavailable ? new Error("the live feed is unavailable") : null}
      status={deriveStatus(f, now, live.connected)}
      now={now}
      sample={f?.isSample ?? true}
      portfolio={portfolio}
      calibration={calibration}
    />
  );
}

const initialState = () => new URLSearchParams(location.search).get("state") ?? "normal";

function SampleApp({ actions }: { actions: ReactNode }) {
  const [stateName, setStateName] = useState(initialState);
  const states = useSampleStates();
  const state = states.data?.find((s) => s.name === stateName) ?? states.data?.[0];
  const base = state && `${fixturesBase}${state.name}/`;
  const live = useSampleLive(state?.name);
  const portfolio = useReport("portfolio", base);
  const calibration = useReport("calibration", base);

  const now = useNow({ frozenAt: state && Date.parse(state.now) }); // frozen at the state's moment
  usePageTitle(true);
  const f = live.data?.forecast;
  const status = deriveStatus(f, now, live.data?.connected ?? true);
  const failed = live.isError || states.isError;
  const badge: { status: Badge; detail?: string } =
    live.data ? { status, detail: statusDetail(status, f, now) }
    : failed ? { status: "stale", detail: "feed unavailable" }
    : { status: "connecting" };

  const choose = (name: string) => {
    setStateName(name);
    const url = new URL(location.href);
    url.searchParams.set("state", name);
    history.replaceState(null, "", url);
  };

  return (
    <>
      <Page
        badge={badge}
        actions={actions}
        live={live.data}
        liveError={live.error}
        status={status}
        now={now}
        sample={f?.isSample ?? true}
        portfolio={portfolio}
        calibration={calibration}
        marketKey={state?.name}
      />
      {states.data && state && <StatePicker states={states.data} value={state.name} onChange={choose} />}
    </>
  );
}
