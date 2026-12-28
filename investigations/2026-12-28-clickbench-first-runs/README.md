# The same engine takes longer in first runs on some days

In a first run each query gets a new process. ClickHouse 26.12.9.19 took 6 to 7% longer than 26.12.7.8 for
the first runs of ClickBench on our server (dual 64-core EPYC 7763, 64 threads on one socket). But we had
measured the older version on 25 December 2026, and the newer one in the night to the 28th. So we ran both in that night,
in turns, three rounds of each:

| Version, measured | `v1` | `v2` | Registering the files, per query |
| --- | ---: | ---: | ---: |
| 26.12.7.8, 25 December | 7.78 s | 8.62 s | 15 and 14 ms |
| 26.12.7.8, 28 December | 8.24 s | 9.04 s | 21 and 20 ms |
| 26.12.9.19, 28 December | 8.32 s | 9.13 s | 22 and 21 ms |

Each total is the sum of the median of the nine timed runs of each query. The last column is the median over all queries, for the `v1` and
the `v2` files.

- **The new version costs 1%.** The rest came with the day: the older version itself took 5 to 6% longer than three days before. The three
  rounds of one version on one day are within 1% of each other, so more rounds on the same day would not have shown it.
- **About 6 ms more go into registering the files,** which every one of the 43 processes does, and the queries take a little longer as well.
  We do not know what was different on the machine.
- **Warm sessions did not change:** 5.96 s on 25 December with the older version and 6.00 s on the 28th with the newer one, on the `v1` files.

Quixote, ClickHouse and chDB are within about 5% of each other in this table. With rounds of different days, the day could decide
who is ahead. So the benchmarks page takes all first runs of ClickBench on the server from one night, with the engines in turns. The earlier rounds
are in the raw data of the set, under `replaced/clickbench-first-runs-of-other-days/`.

`26.12.7.8/` and `26.12.9.19/` have the results of the 28th, as `benchmarks/clickbench/suite.py` writes them.
