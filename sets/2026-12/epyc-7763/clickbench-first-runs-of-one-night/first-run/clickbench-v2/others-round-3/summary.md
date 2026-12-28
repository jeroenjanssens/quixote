# ClickBench, first run (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 6e3c83ef9c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 13.62 s (43/43) | 13.18 s (43/43) | 12.53 s (43/43) | 12.93 s (43/43) | 8.84 s (43/43) | 9.08 s (43/43) |
