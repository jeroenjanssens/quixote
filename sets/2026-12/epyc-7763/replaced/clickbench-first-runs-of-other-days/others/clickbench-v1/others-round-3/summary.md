# ClickBench, first run (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 080dc5709c, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 12.68 s (43/43) | 12.36 s (43/43) | 13.06 s (43/43) | 55.93 s (43/43) | 7.83 s (43/43) |
