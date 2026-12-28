# Would other engines be faster if we built them ourselves?

We measure the Python packages of the other engines. A package has to run on older processors too, so a build for the processor of our
server might be faster. We tried that for two engines, in warm sessions at 64 threads (dual 64-core EPYC 7763, one socket), with package and build in
turns, two rounds of each. Each total is the sum of the median of all timed runs of each query.

## DuckDB: no difference

The development build of DuckDB 2.1 that we measure (`2.1.0.dev2612211253`), and the same commit of the engine (`168f583e`) from `build_duckdb.sh`: the build of
DuckDB's own packages, with `-O3 -march=x86-64-v3`. DuckDB already makes its packages for processors with AVX2.

| Data | Package | Our build | Difference |
| --- | ---: | ---: | ---: |
| TPC-H SF 100, `v1` | 16.60 s | 16.59 s | -0.1% |
| TPC-H SF 100, `v2` | 11.20 s | 11.09 s | -1.0% |
| ClickBench, `v1` | 8.36 s | 8.44 s | +1.0% |
| ClickBench, `v2` | 8.72 s | 8.67 s | -0.6% |

## DataFusion: 4 to 6% less time

DataFusion 56.0.0 as on PyPI, for any x86-64 processor, and the same source built with `RUSTFLAGS="-C target-cpu=x86-64-v3"`, Rust 1.99.0 and maturin 1.13.3 in
the image that manylinux packages are built in:

| Data | Package | Our build | Difference |
| --- | ---: | ---: | ---: |
| TPC-H SF 100, `v1` | 27.65 s | 26.57 s | -3.9% |
| TPC-H SF 100, `v2` | 25.02 s | 24.13 s | -3.6% |
| ClickBench, `v1` | 10.75 s | 10.17 s | -5.4% |
| ClickBench, `v2` | 11.03 s | 10.39 s | -5.8% |

- Our build has only one round on ClickBench with the `v1` files. Another program ran beside the other one, so it does not count.
- On TPC-H the rounds of one build are up to 21% apart, more than the builds. DataFusion sometimes takes longer there with the same files, as
  `../2026-12-26-datafusion-one-longer-session/` shows. So only the ClickBench rows are good evidence.
- No engine would change its place in a table of the benchmarks page. The page shows the package, because that is what a user installs.

`results/` has everything as the suites write it. The engine `duckdb-own-metadata-cache` is our build of DuckDB, and `datafusion-avx2-pushdown` that of DataFusion.
