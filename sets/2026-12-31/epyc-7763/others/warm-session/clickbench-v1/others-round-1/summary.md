# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 3f960bec1c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build | DuckDB development build (metadata cache) | DataFusion | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 9.51 s (43/43) | 9.13 s (43/43) | 8.53 s (43/43) | 8.39 s (43/43) | 12.65 s (43/43) | 10.96 s (43/43) | 6.10 s (43/43) |
| 32 |  |  |  |  |  |  | 6.78 s (43/43) |
| 16 |  |  |  |  |  |  | 10.22 s (43/43) |
| 8 |  |  |  |  |  |  | 18.16 s (43/43) |
