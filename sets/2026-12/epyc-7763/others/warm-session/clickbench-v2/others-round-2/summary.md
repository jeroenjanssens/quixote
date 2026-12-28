# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 080dc5709c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 9.97 s (43/43) | 9.62 s (43/43) | 10.87 s (43/43) | 7.60 s (43/43) | 6.58 s (43/43) |
| 32 |  | 12.38 s (43/43) | 13.30 s (43/43) | 8.59 s (43/43) | 7.09 s (43/43) |
| 16 |  | 20.78 s (43/43) | 20.33 s (43/43) | 12.81 s (43/43) | 10.26 s (43/43) |
| 8 |  | 38.79 s (43/43) | 36.52 s (43/43) | 22.57 s (43/43) | 18.01 s (43/43) |
