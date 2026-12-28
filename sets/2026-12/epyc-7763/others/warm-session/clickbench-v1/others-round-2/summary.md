# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 080dc5709c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 9.53 s (43/43) | 9.05 s (43/43) | 10.79 s (43/43) | 8.29 s (43/43) | 5.98 s (43/43) |
| 32 |  | 12.24 s (43/43) | 13.28 s (43/43) | 9.93 s (43/43) | 6.58 s (43/43) |
| 16 |  | 21.08 s (43/43) | 20.96 s (43/43) | 15.48 s (43/43) | 10.04 s (43/43) |
| 8 |  | 40.06 s (43/43) | 37.82 s (43/43) | 27.56 s (43/43) | 17.76 s (43/43) |
