# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 6e3c83ef9c, core pinning: physical.

| Threads | DuckDB development build (metadata cache) | ClickHouse local |
| ---: | ---: | ---: |
| 64 | 8.59 s (43/43) | 6.63 s (43/43) |
| 32 | 11.02 s (43/43) | 7.12 s (43/43) |
| 16 | 18.34 s (43/43) | 10.30 s (43/43) |
| 8 | 33.87 s (43/43) | 18.20 s (43/43) |
