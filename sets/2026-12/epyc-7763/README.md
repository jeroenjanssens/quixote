# The server's results of December 2026

One socket of a server with two AMD EPYC 7763 and 512 GB of memory. [How we benchmark](https://github.com/kenn-io/quixote/blob/main/docs/benchmarking.md)
says how we measured. Nothing in the result files is changed.

| Directory | What it has | Measured (UTC) | Commit of the scripts |
| --- | --- | --- | --- |
| `others` | DataFusion 56.0.0, DuckDB 2.0.1, Polars 2.2.0 | 23 December 21:18 to 25 December 14:32 | `080dc570` |
| `chdb-and-clickhouse` | chDB 4.6.0 | 25 December 15:28 to 26 December 05:23 | `726266f9` |
| `clickhouse-26.12.9-and-duckdb-2.1` | ClickHouse 26.12.9.19, DuckDB 2.1.0.dev2612211253 | 28 December 00:44 to 28 December 14:26 | `6e3c83ef` |
| `clickbench-first-runs-of-one-night` | ClickHouse 26.12.9.19, DataFusion 56.0.0, DuckDB 2.0.1, 2.1.0.dev2612211253, Quixote 0.6.0, commit `f403a6a8`, chDB 4.6.0, in turns | 28 December 06:32 to 28 December 10:34 | `6e3c83ef`, `f403a6a8` |
| `release` | Quixote 0.5.1 | 23 December 20:41 to 26 December 16:10 | `f5ad8f21` |
| `main` | Quixote 0.6.0, commit `f403a6a8` | 27 December 15:50 to 27 December 20:00 | `f403a6a8` |
| `control` | DuckDB 2.0.1, again, to see whether the machine became faster or slower | 25 December 11:03 to 27 December 20:35 | `080dc570` |
| `replaced` | Results that do not count, with the reason below | | |

DuckDB, warm session, 64 threads, `v1` files, in every round and control: 18.5 to 18.6 s on TPC-H SF 100 and 9.1 s
on ClickBench, from 24 to 26 December. So the server did not become faster or slower.

## What does not count, and why

- **`replaced/clickbench-first-runs-of-other-days`.** On some days every new process starts more slowly on this server, and three engines are within 5% of each
  other in first runs of ClickBench. So all rounds of this table come from one night, with the engines in turns
  ([what we saw](../../../investigations/2026-12-28-clickbench-first-runs)). These are the earlier rounds of every engine.
- **Older versions of chDB and ClickHouse.** `others` also has chDB 4.5.1 and ClickHouse 26.12.2.9, and `chdb-and-clickhouse` has ClickHouse 26.12.7.8. While we measured,
  newer releases came out, and we measured both engines again from the start. The files stay where they are, because the
  records beside them name them. [`older-results.json`](../../../older-results.json) lists each one. Rounds that have only
  these versions are in `replaced/older-clickhouse-and-chdb`.
- **`replaced/chdb-4.5.1-first-runs`.** First runs of ClickBench, repeated after we found that our clock ran while Python
  loaded pandas ([#592](https://github.com/kenn-io/quixote/pull/592)).
- **`replaced/other-load`.** We repeated a result if other programs were busy beside one of its queries, or if
  another benchmark of ours ran on the other socket at the same time. These are 48 results, 12 of
  them more than once. The name of each file has its place in the set. The totals of the new results differ from the old ones
  by -2.5% to +3.4%, and by -0.1% in the middle. The company was mostly a health check of the server, which uses one to two seconds of
  processor time every 15 seconds. It ran all the time, beside every engine, and matters only to queries that take less than a second.

During part of the night from 24 to 25 December, one thread of another benchmark of ours ran on the
other socket, with its own memory. DuckDB's totals in the rounds beside it differ by 0.1% from the others,
less than two rounds usually do. So we did not repeat those.

`large-pages.json` beside a `suite.json` says how often the system had to look for large memory pages during each
result. It has the results since 25 December, 11:17 UTC.
