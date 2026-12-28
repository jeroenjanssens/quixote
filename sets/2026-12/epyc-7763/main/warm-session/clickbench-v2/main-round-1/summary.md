# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source f403a6a86f, core pinning: physical.

| Threads | Quixote (SQL) | Quixote (SQL, opened scan) |
| ---: | ---: | ---: |
| 64 | 5.91 s (43/43) | 5.74 s (43/43) |
| 32 |  | 6.77 s (43/43) |
| 16 |  | 11.27 s (43/43) |
| 8 |  | 21.17 s (43/43) |
