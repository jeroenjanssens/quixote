# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD Ryzen AI 9 HX 370 w/ Radeon 890M

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 3c77cb7fff, core pinning: physical.

| Threads | DuckDB | DuckDB (metadata cache) | DataFusion (metadata cache, pushdown) | chDB | ClickHouse local |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 12 | 30.04 s (43/43) | 29.52 s (43/43) | 42.31 s (43/43) | 26.62 s (43/43) | 23.53 s (43/43) |
