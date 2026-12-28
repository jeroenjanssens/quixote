# ClickBench, first run (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 6e3c83ef9c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 12.79 s (43/43) | 12.58 s (43/43) | 12.11 s (43/43) | 13.06 s (43/43) | 8.01 s (43/43) | 8.27 s (43/43) |
