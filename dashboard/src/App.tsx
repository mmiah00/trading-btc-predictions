import { useState, type ReactNode } from "react";
import { LiquidMetal } from "./components/background/LiquidMetal.tsx";
import { StatePicker } from "./components/dev/StatePicker.tsx";
import { CurrentPrice } from "./components/layout/CurrentPrice.tsx";
import { Footer } from "./components/layout/Footer.tsx";
import { Header } from "./components/layout/Header.tsx";
import { HowItWorks } from "./components/layout/HowItWorks.tsx";
import { StatusBadge } from "./components/layout/StatusBadge.tsx";
import { NextSettlement } from "./components/market/NextSettlement.tsx";
import { Panel } from "./components/shared/Panel.tsx";
import { Placeholder } from "./components/shared/Placeholder.tsx";
import { Section } from "./components/shared/Section.tsx";
import type { Book } from "./data/schema.ts";
import { useReport } from "./data/useReport.ts";
import { fixturesBase, useSampleLive, useSampleStates } from "./data/useSample.ts";
import { ago, money, percent, timeET } from "./lib/format.ts";
import { deriveStatus } from "./lib/status.ts";
import { useNow } from "./lib/useNow.ts";
import styles from "./App.module.css";

const initialState = () => new URLSearchParams(location.search).get("state") ?? "normal";

const bookLine = (name: string, b: Book) =>
  b.summary.events === 0
    ? `${name}: no trades yet`
    : `${name}: ${b.days.length} days, ${b.summary.events.toLocaleString("en-US")} events, ${money(b.summary.netUsd, 2, true)}`;

const failed = (what: string, err: Error | null) => (err ? `Couldn't load ${what}: ${err.message}` : `Loading ${what}…`);

export default function App() {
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

  const signals = live.data?.signals?.signals ?? [];
  const p = portfolio.data, c = calibration.data, h = live.data?.history;
  let marketLine: ReactNode = failed("the live feed", live.error);
  if (live.data)
    marketLine = f?.quantiles
      ? `Model v${f.modelVersion}: ${f.quantiles.length} quantiles and a ${f.fan.length}-point fan to ${timeET(f.settlesAt)}. ${h?.points.length ?? 0} prices over 24 hours, ${live.data.ticks.length} live ticks.`
      : `No forecast published. ${h?.points.length ?? 0} prices over 24 hours.`;

  return (
    <>
      <LiquidMetal />
      <main className={styles.page}>
        <Header
          badge={<StatusBadge status={live.data ? status : live.isError || states.isError ? "stale" : "connecting"} detail={live.isError || states.isError ? "feed unavailable" : detail} />}
          sample={sample}
        >
          <CurrentPrice tick={live.data?.ticks.at(-1)} now={now} sample={sample} />
          <NextSettlement forecast={f} status={status} now={now} loading={!live.data} />
        </Header>

        <Section number={1} title="Portfolio" lede="Results after fees, from real-money trading and from paper trading.">
          <Panel>
            <Placeholder
              milestone={2}
              what="Live and paper tabs: net result, events traded, average per event with its 95% range, largest fall from a peak, and the cumulative chart."
            >
              {p ? `${bookLine("Live", p.live)} · ${bookLine("Paper", p.paper)}` : failed("portfolio.json", portfolio.error)}
            </Placeholder>
          </Panel>
        </Section>

        <Section
          number={2}
          title="Price, signals and the next settlement"
          lede="The shaded fan will show the model's 50% and 90% ranges up to the next settlement. Each dot is a 1-in-50 outcome: a spread of possibilities, not a price target."
        >
          <Panel>
            <Placeholder milestone={3} height={380} what="Price history, settled signals, the forecast fan, the 50-dot plot and the price-level slider.">
              {marketLine}
            </Placeholder>
          </Panel>
        </Section>

        <Section
          number={3}
          title="Are the probabilities honest?"
          lede="If the model says 70%, it should happen about 7 times in 10. Dots near the diagonal mean the probabilities can be trusted."
        >
          <Panel>
            <Placeholder milestone={4} what="Calibration chart and interval coverage.">
              {c
                ? `${c.forecasts.toLocaleString("en-US")} forecasts over ${c.events.toLocaleString("en-US")} hours in ${c.bins.length} bins. The 50% range held ${c.coverage50 === null ? "n/a" : percent(c.coverage50 * 100)}, the 90% range ${c.coverage90 === null ? "n/a" : percent(c.coverage90 * 100)}.`
                : failed("calibration.json", calibration.error)}
            </Placeholder>
          </Panel>
        </Section>

        <Section number={4} title="Recent settled signals" lede="A signal appears only after its hour settles.">
          <Panel>
            <Placeholder milestone={4} height={180} what="The signal log.">
              {live.data
                ? `${signals.length} settled signals in the last 24 hours, ${signals.filter((s) => s.won).length} won.${signals.length && signals.every((s) => s.level === undefined) ? " Strike levels and settlement values withheld." : ""}`
                : failed("signals", live.error)}
            </Placeholder>
          </Panel>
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
