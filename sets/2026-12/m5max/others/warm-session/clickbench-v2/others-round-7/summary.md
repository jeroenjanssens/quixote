# ClickBench, warm session (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB |
| ---: | ---: | ---: | ---: | ---: |
| 18 | 10.06 s (43/43) | 9.85 s (43/43) | 8.83 s (43/43) | 7.79 s (43/43) |
