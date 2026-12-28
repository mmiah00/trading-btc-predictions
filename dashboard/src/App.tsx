import { useState } from "react";
import { LiquidMetal } from "./components/background/LiquidMetal.tsx";
import { StatePicker } from "./components/dev/StatePicker.tsx";
import { CurrentPrice } from "./components/layout/CurrentPrice.tsx";
import { Footer } from "./components/layout/Footer.tsx";
import { Header } from "./components/layout/Header.tsx";
import { HowItWorks } from "./components/layout/HowItWorks.tsx";
import { StatusBadge } from "./components/layout/StatusBadge.tsx";
import { ThemeToggle } from "./components/layout/ThemeToggle.tsx";
import { CalibrationSection } from "./components/calibration/CalibrationSection.tsx";
import { MarketSection } from "./components/market/MarketSection.tsx";
import { PortfolioSection } from "./components/portfolio/PortfolioSection.tsx";
import { SignalTable } from "./components/signals/SignalTable.tsx";
import { NextSettlement } from "./components/market/NextSettlement.tsx";
import { Section } from "./components/shared/Section.tsx";
import { useReport } from "./data/useReport.ts";
import { fixturesBase, useSampleLive, useSampleStates } from "./data/useSample.ts";
import { ago } from "./lib/format.ts";
import { deriveStatus } from "./lib/status.ts";
import { useTheme } from "./lib/theme.ts";
import { useNow } from "./lib/useNow.ts";
import styles from "./App.module.css";

const initialState = () => new URLSearchParams(location.search).get("state") ?? "normal";


export default function App() {
  const [theme, setTheme] = useTheme();
  const [stateName, setStateName] = useState(initialState);
  const states = useSampleStates();
  const state = states.data?.find((s) => s.name === stateName) ?? states.data?.[0];
  const base = state && `${fixturesBase}${state.name}/`;
  const live = useSampleLive(state?.name);
  const portfolio = useReport("portfolio", base);
  const calibration = useReport("calibration", base);

  const now = useNow(state && Date.parse(state.now)); // sample mode: frozen at the state's moment
  const f = live.data?.forecast;
  const status = deriveStatus(f, now, live.data?.connected ?? true);
  const sample = f?.isSample ?? true;
  const detail =
    f && (status === "live" || status === "settling") ? `model v${f.modelVersion}`
    : f && status === "stale" ? `last update ${ago(now - Date.parse(f.generatedAt))}`
    : undefined;

  const choose = (name: string) => {
    setStateName(name);
    const url = new URL(location.href);
    url.searchParams.set("state", name);
    history.replaceState(null, "", url);
  };

  return (
    <>
      <LiquidMetal light={theme === "light"} />
      <main className={styles.page}>
        <Header
          badge={<StatusBadge status={live.data ? status : live.isError || states.isError ? "stale" : "connecting"} detail={live.isError || states.isError ? "feed unavailable" : detail} />}
          actions={<ThemeToggle theme={theme} onChange={setTheme} />}
          sample={sample}
        >
          <CurrentPrice tick={live.data?.ticks.at(-1)} now={now} sample={sample} />
          <NextSettlement forecast={f} status={status} now={now} loading={!live.data} />
        </Header>

        <Section number={1} title="Portfolio" lede="Results after fees, from real-money trading and from paper trading.">
          <PortfolioSection portfolio={portfolio.data} error={portfolio.error} now={now} />
        </Section>

        <Section
          number={2}
          title="Price, signals and the next settlement"
          lede="The shaded fan shows the model's 50% and 90% ranges up to the next settlement. Each dot on the right is a 1-in-50 outcome: a spread of possibilities, not a price target."
        >
          <MarketSection key={state?.name} live={live.data} now={now} status={status} />
        </Section>

        <Section
          number={3}
          title="Are the probabilities honest?"
          lede="If the model says 70%, it should happen about 7 times in 10. Dots near the diagonal mean the probabilities can be trusted."
        >
          <CalibrationSection calibration={calibration.data} error={calibration.error} now={now} />
        </Section>

        <Section number={4} title="Recent settled signals" lede="A signal appears only after its hour settles.">
          <SignalTable signals={live.data?.signals?.signals} loading={!live.data} error={live.error} now={now} />
        </Section>

        <Section number={5} title="How it works">
          <HowItWorks />
        </Section>

        <Footer sample={sample} />
      </main>
      {states.data && state && <StatePicker states={states.data} value={state.name} onChange={choose} />}
    </>
  );
}
