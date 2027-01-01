# Feature registry

`features.csv` lists every model input: what it is, why it should work, where it comes from, what it feeds, and the rule it must pass. Writing an input's definition and pass rule down **before** testing it keeps results from shaping the test.

## Rules

1. An input's exact definition and pass rule are fixed when it moves to `testing`, before its test runs. Commit the file then, so git records the date.
2. After a test has run, a definition is never edited. A changed version gets a new row with a new id, such as `l_flow_15_v2`, and `variants_tried` goes up.
3. Every result is recorded, including failures, since testing many inputs makes a lucky pass likely.
4. Change one thing at a time against the current model. A held-out period is used once.

## Held-out data

No test has used data after 2026-11-01 (checked 2026-12-27: every saved forecast and test stops there, and no `--final` check has run). That data is finite and shared, and every look at it spends some of its value, so it is split:

| Stretch | Events settling | Use |
|---|---|---|
| Confirmation | 2026-11-01 to 2026-11-30 | One confirmation run for a test that passed on its registered period. After five uses it is retired, and a new confirmation stretch is taken from data recorded later, never from the go-live stretch |
| Go-live | 2026-12-01 onward | Only for go-live decisions: Decision 54 and starting Phase 4. Never for confirming a single input or strategy |
| E7-S | Recorded 2027-01-11 to 2027-01-17 | E7-S's own held-out week (`e7s/functions.R`) |
| E9-M | Its own live quotes and fills, from its live start | A prospective sample collected after registration, used only by E9-M. It spends none of the stretches above and doesn't count toward Decision 54 (plan Decision 80) |

Every use is a row in `holdout.csv` (date, test, stretch, period, result), written when the run happens, pass or fail. Fitting the model that paper trading uses on all data (`model/fit.R`) is not a test, but it means a go-live check must refit without the go-live stretch.

## Test ledger

`tests.csv` has one row per registered test (plan Decision 89). The row is written when the test is registered, with its family, the family's size, and α, and is completed when the test runs. A family is the set of tests that would each, on passing, change the same thing. Its size is fixed when its first test is registered, and a test thought of later starts a new family. Within a family, Holm's step-down correction at one-sided α = 0.025 decides passes: sort the family's p-values from smallest, and the i-th smallest passes only if it and every smaller one is at most 0.025 / (size − i + 1). In R, `p.adjust(p, "holm", n = family_size)` gives `holm_p`, and a test passes when `holm_p` ≤ 0.025 and its own rule passes. Computing it before the whole family has run is safe: later results can only lower a test's `holm_p`, so a pass stands.

The seven tests running on December 30, 2026 were registered before the ledger existed. They form one family, keep their own pass rules, and report `holm_p` alongside without it deciding anything.

Pass rules registered from December 30 on include plateau checks (plan Decision 90): each threshold moved 20% either way must pass too, and in calendar months and 4-hour blocks of the settlement hour (New York time), at least two-thirds of groups must be positive with no group's interval entirely below zero. For these tests, a confirmation run only needs the same sign as the registered result.

| Column | Meaning |
|---|---|
| `id` | The test's row in `features.csv` |
| `registered` | When the definition and pass rule were fixed |
| `family`, `family_size` | The family it is corrected within, and its size, fixed in advance |
| `alpha` | One-sided level for the family (0.025, the same bar as a 95% interval excluding zero) |
| `estimate`, `low`, `high` | The result and its 95% interval, in the test's own units (cents per contract for profits) |
| `p` | One-sided p-value against no effect. A bootstrap with no draw at or below zero records 1 / draws, an upper bound |
| `holm_p` | Holm-adjusted p within the family |
| `verdict` | pass, fail, or inconclusive under the test's own rule |
| `confirmation` | The confirmation run's result, if any (also logged in `holdout.csv`) |
| `run` | When the test ran |

## Status

| Status | Meaning |
|---|---|
| `candidate` | Named, not yet tested; the definition may still be refined |
| `testing` | Definition and pass rule fixed; test running |
| `shadow` | Computed live and logged, contributing nothing |
| `passed` | Passed its registered test, confirmation included, but trades nothing by itself; what it leads to needs its own row and test |
| `active` | Used by the model |
| `probation` | Under review after weak recent results |
| `rejected` | Failed its test, or another version was better |
| `retired` | Turned off after being active; the record stays |
| `frozen` | Not to be tested under the current plan (the E7-L rows, plan Decision 81); a later round needs a new row and counts as another variant |

The four `active` rows are the core of the model that paper trading uses. Under the plan's gates (Section 10.1), nothing reaches `active` for real money until the Phase 2 simulator shows it pays after costs.

## Columns

| Column | Meaning |
|---|---|
| `id` | Short name, used in code and results |
| `family` | volatility, calendar, shape, direction, bias (a pricing bias traded directly, not a model input), or ladder (strikes priced out of line with each other, traded directly) |
| `class` | price-derived, market activity, external event, or calendar |
| `experiment` | The test that judges it |
| `hypothesis` | Why it should work: who is slow or wrong |
| `definition` | Exactly how it is computed |
| `source` | Where the data comes from |
| `frequency` | How often it updates |
| `horizon` | How far ahead it predicts |
| `feeds` | The part of the model it changes: width, shape, short drift, or hour drift |
| `baseline` | What it must beat |
| `fallback` | What happens when its data is missing or stale. Missing is never treated as zero. |
| `pass_rule` | What it must show, on data it wasn't fitted on |
| `variants_tried` | How many versions have been tested |
| `review` | How often it is rechecked once in use, and when it is demoted |
| `registered` | When the definition and pass rule were fixed; blank for candidates |
| `status` | See above |
| `result` | What the test found |

Read it in R with `read.csv("research/registry/features.csv")`.
