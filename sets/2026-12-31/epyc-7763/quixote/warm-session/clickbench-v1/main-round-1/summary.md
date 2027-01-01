# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 3f960bec1c, core pinning: physical.

| Threads | Quixote (SQL) | Quixote (SQL, opened scan) |
| ---: | ---: | ---: |
| 64 | 4.97 s (43/43) | 4.76 s (43/43) |
| 32 |  | 5.92 s (43/43) |
| 16 |  | 10.19 s (43/43) |
| 8 |  | 19.38 s (43/43) |
