# Feature registry

`features.csv` lists every model input: what it is, why it should work, where it comes from, what it feeds, and the rule it must pass. Writing an input's definition and pass rule down **before** testing it keeps results from shaping the test.

## Rules

1. An input's exact definition and pass rule are fixed when it moves to `testing`, before its test runs. Commit the file then, so git records the date.
2. After a test has run, a definition is never edited. A changed version gets a new row with a new id, such as `l_flow_15_v2`, and `variants_tried` goes up.
3. Every result is recorded, including failures, since testing many inputs makes a lucky pass likely.
4. Change one thing at a time against the current model. A held-out period is used once.

## Status

| Status | Meaning |
|---|---|
| `candidate` | Named, not yet tested; the definition may still be refined |
| `testing` | Definition and pass rule fixed; test running |
| `shadow` | Computed live and logged, contributing nothing |
| `active` | Used by the model |
| `probation` | Under review after weak recent results |
| `rejected` | Failed its test, or another version was better |
| `retired` | Turned off after being active; the record stays |

The four `active` rows are the core of the model that paper trading uses. Under the plan's gates (Section 10.1), nothing reaches `active` for real money until the Phase 2 simulator shows it pays after costs.

## Columns

| Column | Meaning |
|---|---|
| `id` | Short name, used in code and results |
| `family` | volatility, calendar, shape, or direction |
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
