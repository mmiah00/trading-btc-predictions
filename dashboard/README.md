# Dashboard

The public record of the trading system: a React + TypeScript site, built from `../dashboard-build-plan.md` (Decision 77). It runs on **sample data** for now; every file says `isSample: true`, and the page says so at the top.

## Run it

```bash
cd dashboard
npm install        # first time only
npm run dev        # then open http://localhost:5173
```

The pill at the bottom right switches between sample page states (normal, final minute, between hours, delayed, halted, off, no live trades, losing streak, Kalshi fields removed). You can also link to one directly, for example `http://localhost:5173/?state=stale`.

Needs Node 22.12 or newer (`.nvmrc` says 26). If `node --version` shows 20, run `nvm use`.

## Commands

| Command | Does |
|---|---|
| `npm run dev` | Local site that reloads as files change |
| `npm run check` | Type check, lint and all tests; run before committing |
| `npm test` | Tests only |
| `npm run fixtures` | Regenerates the sample data in `public/fixtures/` after editing `scripts/fixtures.ts` |
| `npm run schema` | Re-exports the report files' JSON Schema to `../publisher/reports/schema/` for R |
| `npm run build` | Production build in `dist/` |

## Where things are

| Path | What |
|---|---|
| `src/data/schema.ts` | The data contract. Everything a visitor receives must pass it; unknown fields are rejected. |
| `src/data/live.ts` | Turns socket messages into page state. The live feed (milestone 5) and the sample replay share it. |
| `src/data/useReport.ts`, `useSample.ts` | Load the report files (portfolio every 3 minutes, calibration hourly) and the sample states. |
| `src/lib/` | Status rules (`status.ts`), formatting (`format.ts`), reading a chance off the 50 outcomes (`probability.ts`), price series (`series.ts`), the theme switch (`theme.ts`), the page clock. |
| `src/index.css` | Both themes. Components use only its role colors (`--accent-text`, `--chart-price`, ...), so a theme is changed in one place. |
| `src/components/background/` | The liquid-metal WebGL background. Its look is set by the constants at the top of `shader.ts`. |
| `src/components/market/` | The price chart. `layout.ts` sets the shared scales; `PriceChart.tsx` stacks the layers (fan, dots, level line, price, signals); `level.ts` sets the slider's range; `describe.ts` words each signal. |
| `src/components/calibration/` | "Are the probabilities honest?": the calibration chart (`CalibrationChart.tsx`) and how often the fan's ranges held. |
| `src/components/signals/` | The signal log: a table on wide screens, cards on phones. |
| `src/components/portfolio/` | The record. `pnl.ts` builds the running total and finds the largest fall to shade; `PnlChart.tsx` draws it; `StatRow.tsx` shows the report's four numbers. |
| `src/components/shared/` | Parts every section uses: glass panel, numbered section, chart frame, shared chart styles and tooltip (`Chart.module.css`, `ChartTip.tsx`), the pressed-button row (`Segmented.tsx`), "Show the numbers" (`Numbers.tsx`), placeholder. |
| `src/components/` | Other page parts: `layout/`, `dev/`. |
| `scripts/fixtures.ts` | The seeded sample-data generator. Levels follow the paper-trading log. |
| `public/fixtures/<state>/` | `live.json` (socket messages a new visitor gets), `portfolio.json`, `calibration.json`. |

## Rules carried from the plan

- The browser does no model math. It only reads the quantiles and summaries it is sent.
- Only settled events are published: signals after their hour settles, and the portfolio through its last settlement (today's day shown as "so far"). The schema rejects anything earlier.
- No secrets in this folder. Anything here can be read by a visitor.
- Search engines are told to stay away (`noindex`) until the public launch.
