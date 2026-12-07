# Replay timing oracle

The test constructs minute bars for January 2, 2026, using KST end labels.
After the 08:45 label is excluded from the session, 44 accepted bars have a
close of 1,000 before the bar labeled 09:30. This gives both momentum
series time to warm up. The 09:30 row is the bar that starts at 09:29.
Its close of 1,001 becomes available for signal calculation at 09:30.

The prior five-minute close and its comparison close are both 1,000.
The previous ROC is therefore zero and the current ROC is
`(1001 / 1000 - 1) × 100 = 0.10%`. It crosses the 0.05% buy threshold
and remains below the 0.20% cap. EMA20 increases from 1,000 to
`1000 + (1001 - 1000) × 2/21`, below the new close. The same close also
triggers a one-minute signal with the configured five-minute lookback.

The five-minute record's legacy `BarKst` is 09:25, the start of its
aggregate. The one-minute record's `BarKst` is 09:29. Both signals occur
at 09:30 KST, or 00:30 UTC. The assertions compute .NET ticks from the
calendar date, the Unix origin, and 600,000,000 ticks per minute.

| Event | KST open | CSV end label | Open | Close | Buy points |
| --- | --- | --- | ---: | ---: | ---: |
| Entry | 09:30 | 09:31 | 1,010 | 1,000 | |
| One-minute diagnostic | 09:31 | 09:32 | 1,007 | 1,000 | -3 |
| Five-minute exit | 09:35 | 09:36 | 1,017 | 1,000 | +7 |
| Ten-minute exit | 09:40 | 09:41 | 1,008 | 1,000 | -2 |
| Fifteen-minute diagnostic | 09:45 | 09:46 | 1,022 | 1,000 | +12 |

One mutation changes the 09:31, 09:33, and 09:36 labeled closes while
keeping all opens fixed. The 09:30 signal and its evidence and fills
must be identical. The second mutation changes the entry open from
1,010 to 1,030 with all closes fixed. The signal evidence stays the
same and the five-minute exit at 1,017 yields −13 points.

The gap case removes the 09:35 end label, so that
the 09:33 and 09:35 opens are separated by one missing minute. Even
though the exact open that would have supplied the five-minute exit
is present, the original events become unavailable. Ending with the
09:35 row leaves both exits pending at EOF. Ending with the 09:30 row
leaves the trigger close without a following open, so it produces no
signal.
