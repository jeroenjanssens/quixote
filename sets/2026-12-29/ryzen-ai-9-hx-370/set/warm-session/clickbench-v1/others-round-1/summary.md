# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD Ryzen AI 9 HX 370 w/ Radeon 890M

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 1170d54d07, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build | DuckDB development build (metadata cache) | DataFusion | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 12 | 29.55 s (43/43) | 29.05 s (43/43) | 26.82 s (43/43) | 26.52 s (43/43) | 53.39 s (43/43) | 43.50 s (43/43) | 22.08 s (43/43) |
