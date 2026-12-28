# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: physical.

| Threads | chDB | ClickHouse local |
| ---: | ---: | ---: |
| 64 | 6.09 s (43/43) | 5.97 s (43/43) |
| 32 | 6.79 s (43/43) | 6.64 s (43/43) |
| 16 | 10.49 s (43/43) | 10.07 s (43/43) |
| 8 | 18.29 s (43/43) | 17.78 s (43/43) |
