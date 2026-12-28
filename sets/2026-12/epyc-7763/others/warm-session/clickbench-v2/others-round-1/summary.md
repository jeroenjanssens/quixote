# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 080dc5709c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 10.00 s (43/43) | 9.67 s (43/43) | 10.83 s (43/43) | 7.72 s (43/43) | 6.53 s (43/43) |
| 32 |  | 12.56 s (43/43) | 13.22 s (43/43) | 8.50 s (43/43) | 6.99 s (43/43) |
| 16 |  | 20.85 s (43/43) | 20.32 s (43/43) | 12.82 s (43/43) | 10.24 s (43/43) |
| 8 |  | 38.97 s (43/43) | 36.63 s (43/43) | 22.36 s (43/43) | 17.93 s (43/43) |
