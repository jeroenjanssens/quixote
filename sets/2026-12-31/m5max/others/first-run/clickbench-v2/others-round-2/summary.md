# ClickBench, first run (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 1170d54d07, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build (metadata cache) | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 18 | 10.18 s (43/43) | 10.37 s (43/43) | 9.92 s (43/43) | 9.16 s (43/43) | 5.66 s (43/43) |
