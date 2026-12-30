# ClickBench, first run (partitioned-100, 99,997,497 rows) on AMD Ryzen AI 9 HX 370 w/ Radeon 890M

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 1170d54d07, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DuckDB development build (metadata cache) | DataFusion (metadata cache, pushdown) | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 12 | 30.57 s (43/43) | 30.55 s (43/43) | 28.35 s (43/43) | 42.96 s (43/43) | 24.37 s (43/43) |
