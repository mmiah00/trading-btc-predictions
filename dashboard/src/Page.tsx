// The whole page, drawn from whatever feeds it: the sample files or the live
// relay (App.tsx picks). It never fetches anything itself.
import type { ReactNode } from "react";
import { CalibrationSection } from "./components/calibration/CalibrationSection.tsx";
import { CurrentPrice } from "./components/layout/CurrentPrice.tsx";
import { Footer } from "./components/layout/Footer.tsx";
import { Header } from "./components/layout/Header.tsx";
import { HowItWorks } from "./components/layout/HowItWorks.tsx";
import { StatusBadge } from "./components/layout/StatusBadge.tsx";
import { MarketSection } from "./components/market/MarketSection.tsx";
import { NextSettlement } from "./components/market/NextSettlement.tsx";
import { PortfolioSection } from "./components/portfolio/PortfolioSection.tsx";
import { Section } from "./components/shared/Section.tsx";
import { SignalTable } from "./components/signals/SignalTable.tsx";
import type { Live } from "./data/live.ts";
import type { Calibration, Portfolio } from "./data/schema.ts";
import type { Badge, Status } from "./lib/status.ts";
import styles from "./App.module.css";

type Report<T> = { data?: T; error: Error | null };

type Props = {
  badge: { status: Badge; detail?: string };
  actions: ReactNode;
  live?: Live; // undefined until the feed first answers
  liveError: Error | null;
  status: Status;
  now: number;
  sample: boolean;
  portfolio: Report<Portfolio>;
  calibration: Report<Calibration>;
  marketKey?: string; // a new key resets the chart's controls
};

export function Page({ badge, actions, live, liveError, status, now, sample, portfolio, calibration, marketKey }: Props) {
  return (
    <main className={styles.page}>
      <Header badge={<StatusBadge {...badge} />} actions={actions} sample={sample}>
        <CurrentPrice tick={live?.ticks.at(-1)} now={now} sample={sample} />
        <NextSettlement forecast={live?.forecast} status={status} now={now} loading={!live} />
      </Header>

      <Section number={1} title="Portfolio" lede="Results after fees, from real-money trading and from paper trading.">
        <PortfolioSection portfolio={portfolio.data} error={portfolio.error} now={now} />
      </Section>

      <Section
        number={2}
        title="Price, signals and the next settlement"
        lede="The shaded fan shows the model's 50% and 90% ranges up to the next settlement. Each dot on the right is a 1-in-50 outcome: a spread of possibilities, not a price target."
      >
        <MarketSection key={marketKey} live={live} now={now} status={status} />
      </Section>

      <Section
        number={3}
        title="Are the probabilities honest?"
        lede="If the model says 70%, it should happen about 7 times in 10. Dots near the diagonal mean the probabilities can be trusted."
      >
        <CalibrationSection calibration={calibration.data} error={calibration.error} now={now} />
      </Section>

      <Section number={4} title="Recent settled signals" lede="A signal appears only after its hour settles.">
        <SignalTable signals={live?.signals?.signals} loading={!live && !liveError} error={liveError} now={now} />
      </Section>

      <Section number={5} title="How it works">
        <HowItWorks />
      </Section>

      <Footer sample={sample} />
    </main>
  );
}
