# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD Ryzen AI 9 HX 370 w/ Radeon 890M

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 6e3c83ef9c, core pinning: physical.

| Threads | DuckDB development build | DuckDB development build (metadata cache) | ClickHouse local |
| ---: | ---: | ---: | ---: |
| 12 | 26.83 s (43/43) | 26.44 s (43/43) | 21.85 s (43/43) |
