# ClickBench, warm session (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 18 | 10.91 s (43/43) | 10.65 s (43/43) | 11.11 s (43/43) | 9.36 s (43/43) | 8.76 s (43/43) | 5.51 s (43/43) |
