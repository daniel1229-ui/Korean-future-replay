# Futures replay timing contract

The CSV timestamp labels the **end** of a one-minute bar in Korea Standard Time
(KST, UTC+09:00). A row labelled `09:11:00` represents
`[09:10:00, 09:11:00)`. The replay maps its Open to `09:10:00` and gives
its Close a synthetic tick at `09:10:59`. These times are deterministic
proxies for minute data.

## What is available at time t

At a contiguous minute boundary `t`, the replay performs these steps:

1. Observe the new bar's Open at `t`. This can settle older outcomes that are
   due at `t` and supplies the fill price for new signals at this boundary.
2. Finalize the preceding bucket and evaluate signals from the closed-bar
   history. Signal calculations may use closes whose bar labels are at or
   before `t`. The Open observed at `t` is a fill proxy and the first tick
   of the new bucket. The new bucket's Open and Close do not enter the
   preceding bucket's indicators.
3. Register any emitted signals at `t` using that Open. The model assumes
   execution at the boundary with no order latency.
4. Give the strategy the new bar's Close at `t + 59s`. It can affect a
   signal only when the next contiguous open finalizes that bucket.

Adjacent bars therefore separate the decision input and its entry proxy. For
example, a signal using the completed `09:11:00` row can first be registered
at `09:11:00` KST using the Open from the row labelled `09:12:00`. The
fully closed history and the engine's readiness gates still determine
whether a signal is emitted.

## Record timestamps and outcomes

- `SignalUtc` and `Entry*Utc` are the open boundary in UTC. The value
  `BarKst` is the legacy indicator bucket start in KST, including the start
  of the five-minute bucket for five-minute signals.
- `DueUtc` is `SignalUtc` plus the evaluation horizon. The known five-
  and ten-minute strategies use their respective horizons. In this offline
  replay the outcomes can use only an Open at the due boundary. The hit
  engine's 30-second acceptance window does not span an additional minute.
- One- and 15-minute diagnostic marks also use eligible Opens at their
  respective boundaries. The replay does not synthesize any of these prices
  from closes, highs or lows.
- `DirectionPoints` is signed gross price movement from entry to exit.
  With a flat 0.20-point round-trip fee, net points per completed trade
  equal gross points minus 0.20. Fees and slippage are outside this replay
  journal. The boundary Open provides a price proxy, without order-book
  depth, spread or an actual fill.
- A discontinuity in regular bar starts closes any pending evaluation before
  the next segment's Open is observed. Indicator histories restart after the
  gap. At the end of input the replayer marks pending evaluations unavailable
  and leaves the last bucket unfinalized because it has no next Open.
- Times in the JSON use the legacy .NET tick scale, 100 ns per tick.
  Fields with a `Utc` suffix use UTC and `BarKst` retains local KST.

## Input and coverage

The engine sorts one instrument's `*-1m.csv` rows across files and rejects
duplicate timestamps. Each label must be a calendar timestamp
`yyyy-MM-dd HH:mm:00`. The first six columns are
`TimeKst,Open,High,Low,Close,Volume`. Their values are unquoted. Additional
columns are allowed. Open and Close must parse as finite positive prices.
High, Low and Volume are present for schema compatibility and do not enter
this replay.

Eligible end labels are `08:46:00` through `15:35:00` KST, inclusive. Other
labels are excluded. The replay rejects input with no eligible rows. Missing
minutes and transitions between represented days are gaps. The program has no
exchange calendar, so it cannot certify that the input includes every expected
trading day, holiday or early close.

The timing tests exercise this single-instrument contract with synthetic
bars. Historical inputs and cross-market validation are outside this demo.
