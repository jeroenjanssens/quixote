# ClickBench, first run (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 18 | 10.39 s (43/43) | 10.02 s (43/43) | 9.12 s (43/43) | 8.00 s (43/43) | 5.58 s (43/43) |
