# ClickBench, warm session (partitioned-100, 99,997,497 rows) on arm

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 6e3c83ef9c, core pinning: none.

| Threads | DuckDB development build | DuckDB development build (metadata cache) | ClickHouse local |
| ---: | ---: | ---: | ---: |
| 18 | 9.61 s (43/43) | 9.68 s (43/43) | 5.36 s (43/43) |
