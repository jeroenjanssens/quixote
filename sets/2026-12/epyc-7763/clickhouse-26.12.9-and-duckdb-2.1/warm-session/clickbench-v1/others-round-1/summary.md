# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 6e3c83ef9c, core pinning: physical.

| Threads | DuckDB development build | DuckDB development build (metadata cache) | ClickHouse local |
| ---: | ---: | ---: | ---: |
| 64 | 8.48 s (43/43) | 8.28 s (43/43) | 6.01 s (43/43) |
| 32 |  | 11.21 s (43/43) | 6.65 s (43/43) |
| 16 |  | 18.91 s (43/43) | 10.11 s (43/43) |
| 8 |  | 35.36 s (43/43) | 17.88 s (43/43) |
