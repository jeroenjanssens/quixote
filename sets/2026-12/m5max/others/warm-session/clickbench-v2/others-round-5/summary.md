# ClickBench, warm session (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 18 | 9.92 s (43/43) | 10.27 s (43/43) | 8.97 s (43/43) | 8.30 s (43/43) | 5.26 s (43/43) |
