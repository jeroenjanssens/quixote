# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 080dc5709c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 9.43 s (43/43) | 9.10 s (43/43) | 12.46 s (43/43) | 10.80 s (43/43) | 8.36 s (43/43) | 5.99 s (43/43) |
| 32 |  | 12.17 s (43/43) |  | 13.40 s (43/43) | 9.86 s (43/43) | 6.61 s (43/43) |
| 16 |  | 21.09 s (43/43) |  | 20.91 s (43/43) | 15.36 s (43/43) | 10.03 s (43/43) |
| 8 |  | 39.92 s (43/43) |  | 37.86 s (43/43) | 27.60 s (43/43) | 17.71 s (43/43) |
