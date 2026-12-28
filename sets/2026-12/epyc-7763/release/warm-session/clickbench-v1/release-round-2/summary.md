# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source f5ad8f212a, core pinning: physical.

| Threads | Quixote (SQL) | Quixote (SQL, opened scan) |
| ---: | ---: | ---: |
| 64 | 9.44 s (43/43) | 8.60 s (43/43) |
| 32 |  | 11.13 s (43/43) |
| 16 |  | 17.35 s (43/43) |
| 8 |  | 30.81 s (43/43) |
