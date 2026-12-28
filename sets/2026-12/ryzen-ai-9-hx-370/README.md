# The mini-PC's results of December 2026

An AMD Ryzen AI 9 HX 370 with 12 cores and 28 GB of memory. [How we benchmark](https://github.com/kenn-io/quixote/blob/main/docs/benchmarking.md)
says how we measured. Nothing in the result files is changed.

| Directory | What it has | Measured (UTC) | Commit of the scripts |
| --- | --- | --- | --- |
| `others` | DataFusion 56.0.0, DuckDB 2.0.1, Polars 2.2.0 | 23 December 12:21 to 25 December 10:09 | `3c77cb7f` |
| `chdb-and-clickhouse` | chDB 4.6.0 | 25 December 12:03 to 27 December 19:21 | `726266f9` |
| `clickhouse-26.12.9-and-duckdb-2.1` | ClickHouse 26.12.9.19, DuckDB 2.1.0.dev2612211253 | 27 December 23:47 to 28 December 12:20 | `6e3c83ef` |
| `release` | Quixote 0.5.1 | 23 December 12:07 to 25 December 10:08 | `a466c7f0` |
| `main` | Quixote 0.6.0, commit `f403a6a8` | 27 December 19:50 to 27 December 23:39 | `f403a6a8` |
| `replaced` | Results that do not count, with the reason below | | |

## What does not count, and why

- **Older versions of chDB and ClickHouse.** `others` also has chDB 4.5.1 and ClickHouse 26.12.2.9. While we measured,
  newer releases came out, and we measured both engines again from the start. The files stay where they are, because the
  records beside them name them. [`older-results.json`](../../../older-results.json) lists each one. Two rounds that have only
  these versions are in `replaced/older-clickhouse-and-chdb`.
- **`release` has no times for ClickBench.** Quixote 0.5.1 runs out of its memory limit in Q32 of ClickBench on this machine, and our scripts of that day then
  threw the times of the other 42 queries away. The benchmarks page does not show 0.5.1, so we did not repeat these rounds.
