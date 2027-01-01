# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 3f960bec1c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build (metadata cache) | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 10.04 s (43/43) | 9.76 s (43/43) | 8.69 s (43/43) | 10.91 s (43/43) | 6.76 s (43/43) |
