# ClickBench, warm session (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 1170d54d07, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build | DuckDB development build (metadata cache) | DataFusion | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 18 | 9.83 s (43/43) | 10.04 s (43/43) | 9.67 s (43/43) | 9.44 s (43/43) | 10.47 s (43/43) | 8.55 s (43/43) | 5.38 s (43/43) |
