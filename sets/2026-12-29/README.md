# The set for Quixote 0.7.0, from 29 December 2026

Every engine runs again, in turns, on the server and on the mini-PC. [How we benchmark](https://github.com/kenn-io/quixote/blob/main/docs/benchmarking.md)
says how we measure. Nothing in the result files is changed.

| | |
| --- | --- |
| Quixote | 0.7.0, the package from the release workflow, commit `1170d54d` |
| DuckDB | 2.0.1, and the development build 2.1.0.dev2612211253 |
| ClickHouse local | 26.12.11.7, released on 29 December 2026 |
| DataFusion | 56.0.0 |
| Polars | 2.2.0 |
| Scripts | of the same commit, `1170d54d` |

`epyc-7763/set` and `ryzen-ai-9-hx-370/set` are what the page shows. `settings` compares ClickHouse with and without the sizes of earlier
joins, which it keeps by default. The whole suite is again not faster without them.

## What is here, and what is not

| Machine | Complete | Still from `sets/2026-12`, with Quixote 0.6.0 |
| --- | --- | --- |
| Server | warm sessions at 64 threads | first runs |
| Mini-PC | TPC-H SF 1 and SF 10, ClickBench | TPC-H SF 100 |
| Laptop | nothing, it was not free | everything |

The server has no results at 32, 16 and 8 threads yet.

## What to know about these results

- **The package.** It is from the workflow run of the commit on `main`. The one on PyPI is from the run for the tag. The 27 files in both are the
  same, byte for byte, and only the times in the archive differ.
- **The package and our own build.** For 0.6.0, Quixote on these two machines was a build of our own. The package was up to 3% faster in
  [our comparison](../../investigations/2026-12-27-builds-and-commits). So a difference between the two sets is not all due to 0.7.0.
  [A comparison of both packages in turns](../../investigations/2026-12-29-quixote-0.6.0-and-0.7.0) is the better source for that.
- **chDB** is not in this set. It is almost the same engine as ClickHouse.
- **The server** had other work on it from 01:22 to 03:15 UTC on 30 December. The suites waited, and what ran beside it was measured again.
- **The mini-PC changed since the last set.** It got an update of its C library on 25 December, and was restarted on the 28th without the
  8 GB of swap that it had before. In first runs, Polars takes 4 to 5 ms longer for each query than it did then. We ran its
  installation of 13 December and the new one in turns, and both take the same time now. So the machine is the reason, and not the installation.
- **The second round of first runs on ClickBench with the `v2` files, on the mini-PC,** read from the disk between 03:17 and 03:40 UTC: DuckDB
  with its default settings 250 GB, DataFusion 159 GB, ClickHouse 37 GB and the development build of DuckDB 17 GB. The files did not all stay in memory then. We do not know
  what took the memory. The round counts like every other.
