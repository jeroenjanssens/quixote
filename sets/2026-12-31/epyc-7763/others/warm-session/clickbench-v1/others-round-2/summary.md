# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 3f960bec1c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build (metadata cache) | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 9.49 s (43/43) | 9.17 s (43/43) | 8.42 s (43/43) | 10.87 s (43/43) | 6.11 s (43/43) |
| 32 |  |  |  |  | 6.72 s (43/43) |
| 16 |  |  |  |  | 10.26 s (43/43) |
| 8 |  |  |  |  | 18.23 s (43/43) |
