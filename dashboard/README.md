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

### The live version

```bash
npm run live       # then open http://127.0.0.1:5173, in two windows if you like
```

This runs the whole live path on your computer: the relay (a Cloudflare Worker, run locally by `wrangler dev`), a stand-in publisher sending made-up messages every second, and the site connected to them. Nothing leaves your computer. Ctrl-C stops it all.

- The first run makes a local publish token in `.dev.vars`. Git ignores that file; don't share it.
- `npm run live -- --engine halted` (or `off`) shows what visitors see when trading stops.
- `npm run live -- --withhold-kalshi` shows the page without strike levels and settlement values.
- To watch the delayed and reconnecting states, run the parts in separate terminals, so you can stop and restart each one: `npm run live:relay`, then `npm run live:reports` once, then `npm run live:site` and `npm run live:publish`. Stop the publisher and the page says "Delayed" within 5 seconds; stop the relay and it says "Reconnecting", then recovers by itself when the relay is back.

## The private preview

The site online, behind a login only you can pass (milestone 6). One Cloudflare Worker serves the page and runs the relay, and Cloudflare Access asks you to log in before anything loads. It went up on December 28, 2026; the address is `RELAY_URL` in `.preview.env`.

**What it costs:** nothing at this size. The Workers Free plan covers the preview. Cloudflare asks for payment details before it turns on R2 (where the report files live) and Zero Trust (the login), even on their free plans.

**One-time setup**, in this order (already done for this account; kept for a rebuild):

1. **Sign in:** `npx wrangler login`. It opens your browser; approve it there.
2. **Storage:** in the Cloudflare dashboard, open R2 Object Storage and finish its free sign-up, until the R2 overview page shows. Then run `npx wrangler r2 bucket create where-btc-reports`. If Wrangler offers to add the bucket to the config, say no; `wrangler.jsonc` already has it.
3. **Login service:** in the dashboard, open Zero Trust. Pick a team name and the Free plan, until the Zero Trust overview shows.
4. **workers.dev address:** open Workers & Pages in the dashboard once; that creates the account's workers.dev address. Don't use "Import a repository" or "Create": `npm run deploy` makes the Worker.
5. **Deploy:** `npm run deploy`. It prints the site's address, `https://where-btc.<your-subdomain>.workers.dev`. For the first minute or so, some requests may get Cloudflare's "error code: 1042" while the new address spreads.
6. **Publish token:** `npm run preview:token`. It sets the relay's publish token on Cloudflare and saves a copy in `.preview.env` (made from `.preview.env.example` if missing), without showing it. Then put the site's address in `RELAY_URL` in `.preview.env`.
7. **Put it behind the login, straight away:**
   - In Workers & Pages, open `where-btc` and find Cloudflare Access (Settings, then Domains & Routes; the dialog is called "Edit Worker access").
   - Set **Scope** to **All traffic**. "Previews only" leaves the site itself open.
   - Keep the **Cloudflare account** policy (Allow): only members of your Cloudflare account get in. Save. It takes effect within about a minute.

   Until then, anyone who knows the address could open it. It shows only an empty page, and the address isn't published anywhere.
8. **Let the publisher through:**
   - In Zero Trust, open Access controls, then Service credentials, and create a service token called `where-btc-publisher`.
   - Put its Client ID and Client Secret in `.preview.env`. The secret is shown only once.
   - In the `where-btc` Access application, add a policy with the action **Service Auth** that includes that token.
9. **Check:** `npm run preview:check` must end with "The preview is behind its login". Until step 8 is done, it skips the publisher's checks.

**To watch it live:**
- **Real data:** `../publisher/deploy/deploy.sh <server ip>` installs the real publishers on the server (`../publisher/README.md`). They read this file's four settings.
- **Sample data:** run `npm run preview:reports` once to upload sample reports, and `npm run preview:publish` while the page is open. When you stop it with Ctrl-C, the page says "Delayed".
  - Use these only while the real publishers aren't running, or they replace real data with made-up data until the next real update.

**To keep watch (milestone 8):** the relay keeps a record of every moment a visitor would have seen a problem. It covers:
- no forecast ("Delayed"), or the forecast off;
- no price;
- the 24-hour line stopping;
- a late report;
- anything refused for failing the contract.

It explains the expected problems itself (release hours, Kalshi's Thursday maintenance, a restart), keeps the record for 30 days, and checks in with healthchecks.io.
- `npm run preview:status` shows the record: what is happening now, and every problem in the last two weeks with its times.
- `npm run preview:audit` watches as a visitor for 10 minutes (`-- --minutes 60` for longer) and checks that nothing restricted arrives: every message passes the contract, Kalshi's fields are withheld, and no signal comes before its hour settled.
- **Alerts:** on healthchecks.io, add a check called "where-btc preview" (period 5 minutes, grace 10 minutes), put its ping URL in `.preview.env` as `WATCH_PING_URL`, and run `npm run preview:alerts`. You'll get an email when visitors would have seen an unexplained problem for 3 minutes, or when a message is refused. If the check-ins stop, healthchecks.io emails you too. It runs on Cloudflare, so it still works if the server goes down.

**To update the site:** run `npm run deploy` again. Wait a minute before uploading reports or running `../publisher/deploy/deploy.sh`.

`.preview.env` holds the preview's secrets. Git ignores it; don't share it.

## Commands

| Command | Does |
|---|---|
| `npm run dev` | Local site on the sample data, reloading as files change |
| `npm run live` | The live path locally: relay, stand-in publisher and site |
| `npm run live:relay`, `live:site`, `live:publish` | The same three parts, one per terminal |
| `npm run live:reports` | Upload fresh sample report files to the local relay |
| `npm run check` | Type check, lint and all unit tests; run before committing |
| `npm run e2e` | Browser tests: builds both sites, starts them, and runs `e2e/` in Chromium (about 40 s) |
| `npm run build:live` | The live build in `dist/`, the folder Cloudflare serves (`npm run build` makes the sample build in `dist-sample/`) |
| `npm run deploy` | Live build, then upload to Cloudflare |
| `npm run preview:token`, `preview:reports`, `preview:publish`, `preview:check` | The private preview: see above |
| `npm run preview:status`, `preview:audit`, `preview:alerts` | Keeping watch on the preview: see above |
| `npm test` | Tests only |
| `npm run fixtures` | Regenerates the sample data in `public/fixtures/` after editing `scripts/fixtures.ts` |
| `npm run schema` | Re-exports the report files' JSON Schema to `../publisher/reports/schema/` for R |

## Where things are

| Path | What |
|---|---|
| `src/data/schema.ts` | The data contract. Everything a visitor receives must pass it; unknown fields are rejected. |
| `src/data/live.ts` | Turns socket messages into page state. The live feed and the sample replay share it. |
| `src/data/feed.ts`, `useLiveFeed.ts` | The live connection: reconnects with growing waits, spots dead connections with a ping, corrects a visitor's wrong clock. |
| `src/data/useReport.ts`, `useSample.ts` | Load the report files (portfolio every 3 minutes, calibration hourly) and the sample states. |
| `src/App.tsx`, `src/Page.tsx` | `App` picks the source (sample files, or the live relay when built with `VITE_FEED=live`); `Page` draws the page from it. |
| `worker/` | The relay (`index.ts`, configured in `wrangler.jsonc`): checks every publisher message against the contract, passes it to every visitor, keeps the last state through restarts, serves the report files and saves new ones from the R reports (`PUT`, with the publish token). `relay.ts` holds the checks; `watch.ts` keeps the record behind `/status` and the alert. |
| `scripts/live/` | `npm run live`: the stand-in publisher (`sim.ts`, `publish.ts`), sample reports (`reports.ts`) and the launcher (`run.ts`). |
| `scripts/preview/` | The private preview's publish token (`token.ts`), login check (`check.ts`), record (`status.ts`), leak audit (`audit.ts`) and alert setting (`alerts.ts`). |
| `scripts/check-publisher.ts` | Checks the real publishers' output against the contract: `node scripts/check-publisher.ts messages FILE` (one message per line), or `portfolio`, `calibration`, `signals`. |
| `public/_headers` | The page's security headers on Cloudflare. Its policy names the one inline script by hash; a test says when to update it. |
| `e2e/` | Browser tests: every sample state at two widths, themes, keyboard, and the live site as Cloudflare serves it. |
| `../.github/workflows/dashboard.yml` | Runs `check`, both builds and the browser tests on GitHub for every push that touches the dashboard. |
| `src/lib/` | Status rules (`status.ts`), formatting (`format.ts`), reading a chance off the 50 outcomes (`probability.ts`), price series (`series.ts`), the theme switch (`theme.ts`), the page clock. |
| `src/index.css` | Both themes. Components use only its role colors (`--accent-text`, `--chart-price`, ...), so a theme is changed in one place. |
| `src/components/background/` | The liquid-metal WebGL background. Its look is set by the constants at the top of `shader.ts`. |
| `src/components/market/` | The price chart. `layout.ts` sets the shared scales; `PriceChart.tsx` stacks the layers (fan, dots, level line, price, signals); `level.ts` sets the slider's range; `describe.ts` words each signal. The "Next hour" view zooms in: 30 minutes of history, the forecast across most of the width, a taller chart with a finer price scale fitted to the forecast (a level beyond it is marked at the edge), and its numbers every 5 and 10 minutes. |
| `src/components/calibration/` | "Are the probabilities honest?": the calibration chart (`CalibrationChart.tsx`) and how often the fan's ranges held. |
| `src/components/signals/` | The signal log: a table on wide screens, cards on phones. |
| `src/components/portfolio/` | The record. `pnl.ts` builds the running total and finds the largest fall to shade; `PnlChart.tsx` draws it; `StatRow.tsx` shows the report's four numbers. |
| `src/components/shared/` | Parts every section uses: glass panel, numbered section, chart frame, shared chart styles and tooltip (`Chart.module.css`, `ChartTip.tsx`), the pressed-button row (`Segmented.tsx`), "Show the numbers" (`Numbers.tsx`). |
| `src/components/` | Other page parts: `layout/`, `dev/`. |
| `scripts/fixtures.ts` | The seeded sample-data generator. Levels follow the paper-trading log. |
| `public/fixtures/<state>/` | `live.json` (socket messages a new visitor gets), `portfolio.json`, `calibration.json`. |

## Rules carried from the plan

- The browser does no model math. It only reads the quantiles and summaries it is sent.
- Only settled events are published: signals after their hour settles, and the portfolio through its last settlement (today's day shown as "so far"). The schema rejects anything earlier.
- No secrets in this folder. Anything here can be read by a visitor. The publish token lives only in `.dev.vars` locally (ignored by git) and as a Cloudflare secret when deployed.
- The relay relays only messages that pass the contract, and withholds Kalshi fields unless told to show them.
- Search engines are told to stay away (`noindex`) until the public launch.
