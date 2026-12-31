# A newer ClickHouse takes longer on a Mac, over TPC-H files in Parquet V2

ClickHouse 26.12.11.7 has higher totals than 26.12.9.19 on our laptop (Apple M5 Max, 18 threads) in TPC-H over the `v2` files.
The speed of a laptop changes from day to day, and the results of the older version were four days old. So on 31 December 2026 we ran
both versions in turns, in warm sessions of `clickhouse-local`:

| Files | 26.12.9.19, each round | 26.12.11.7, each round |
| --- | --- | --- |
| TPC-H SF 10, `v2` | 3.39, 3.47, 3.60, 3.68, 3.57 s | 3.98, 4.09, 4.06, 4.18, 4.12 s |
| TPC-H SF 10, `v1` | 4.95 s | 5.05 s |
| ClickBench, `v2` | 5.22, 5.19, 5.27, 5.19 s | (5.40), 5.31, 5.26, 5.19 s |
| ClickBench, `v1` | 5.49 s | 5.41 s |

- **It is the version, and not the day.** Over the `v2` files of TPC-H the newer one takes about 15% longer. All 22 queries take longer, by 3 to 24%.
- **We see it nowhere else.** ClickBench takes the same time with both. On our server (AMD EPYC 7763, 64 threads) and on a mini-PC (AMD Ryzen AI 9 HX 370, 12 threads), the
  totals of the two versions over the `v2` files of TPC-H are within 1% of each other in warm sessions, except for SF 1 on the mini-PC with 6%. There we did not run them in turns.
- **We do not know the reason.** It may be how the release for the Mac was built, or a change that matters only on this processor. We did not look into it.

The benchmarks page shows 26.12.11.7, because every engine runs in the newest stable release of one day. The round in brackets does not count:
other programs were busy beside two of its queries. The `v1` files ran once with each version, which is enough to see that nothing large changed there.

`26.12.9.19/` and `26.12.11.7/` have the results, as `benchmarks/tpch/suite.py` and `benchmarks/clickbench/suite.py` write them.
