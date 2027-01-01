# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 3f960bec1c, core pinning: physical.

| Threads | Quixote (SQL) | Quixote (SQL, opened scan) |
| ---: | ---: | ---: |
| 64 | 4.98 s (43/43) | 4.74 s (43/43) |
| 32 |  | 5.90 s (43/43) |
| 16 |  | 10.20 s (43/43) |
| 8 |  | 19.35 s (43/43) |
