# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: physical.

| Threads | chDB | ClickHouse local |
| ---: | ---: | ---: |
| 64 | 6.50 s (43/43) | 6.63 s (43/43) |
| 32 | 7.02 s (43/43) | 7.03 s (43/43) |
| 16 | 10.62 s (43/43) | 10.26 s (43/43) |
| 8 | 18.60 s (43/43) | 18.01 s (43/43) |
