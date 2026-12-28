# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source f5ad8f212a, core pinning: physical.

| Threads | Quixote (SQL) | Quixote (SQL, opened scan) |
| ---: | ---: | ---: |
| 64 | 16.48 s (43/43) | 15.70 s (43/43) |
| 32 |  | 18.52 s (43/43) |
| 16 |  | 26.77 s (43/43) |
| 8 |  | 41.91 s (43/43) |
