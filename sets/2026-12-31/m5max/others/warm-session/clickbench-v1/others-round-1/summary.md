# ClickBench, warm session (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 1170d54d07, core pinning: none.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build | DuckDB development build (metadata cache) | DataFusion | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 18 | 10.82 s (43/43) | 11.05 s (43/43) | 9.82 s (43/43) | 10.26 s (43/43) | 11.39 s (43/43) | 9.35 s (43/43) | 5.62 s (43/43) |
