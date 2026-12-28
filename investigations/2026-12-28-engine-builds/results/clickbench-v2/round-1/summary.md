# ClickBench, warm session (partitioned-100, 99,997,497 rows) on AMD EPYC 7763 64-Core Processor

Total of median seconds across passed queries (3 timed runs per query; all 43 queries (Q00-Q42)). Source 79c4716d7d, core pinning: physical.

| Threads | DuckDB development build (metadata cache) | DuckDB own build (metadata cache) | DataFusion AVX2 build (metadata cache, pushdown) | DataFusion (metadata cache, pushdown) |
| ---: | ---: | ---: | ---: | ---: |
| 64 | 8.64 s (43/43) | 8.65 s (43/43) | 10.38 s (43/43) | 11.07 s (43/43) |
