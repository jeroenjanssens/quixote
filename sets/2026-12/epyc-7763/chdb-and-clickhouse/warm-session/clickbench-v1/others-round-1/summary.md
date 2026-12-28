# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 726266f92f, core pinning: physical.

| Threads | chDB | ClickHouse local |
| ---: | ---: | ---: |
| 64 | 6.10 s (43/43) | 5.94 s (43/43) |
| 32 | 6.78 s (43/43) | 6.57 s (43/43) |
| 16 | 10.46 s (43/43) | 10.08 s (43/43) |
| 8 | 18.34 s (43/43) | 17.80 s (43/43) |
