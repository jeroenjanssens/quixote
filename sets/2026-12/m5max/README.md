# The laptop's results of December 2026

An Apple M5 Max with 18 cores and 128 GB of memory, on mains power. [How we benchmark](https://github.com/kenn-io/quixote/blob/main/docs/benchmarking.md)
says how we measured. Nothing in the result files is changed.

| Directory | What it has | Measured (UTC) | Commit of the scripts |
| --- | --- | --- | --- |
| `others` | DataFusion 56.0.0, DuckDB 2.0.1, Polars 2.2.0, chDB 4.6.0 | 27 December 12:04 to 28 December 04:36 | `726266f9` |
| `others-25-december` | ClickHouse 26.12.7.8, DataFusion 56.0.0, DuckDB 2.0.1, Polars 2.2.0, chDB 4.6.0 | 25 December 11:13 to 25 December 18:24 | `726266f9` |
| `clickhouse-26.12.9-and-duckdb-2.1` | ClickHouse 26.12.9.19, DuckDB 2.1.0.dev2612211253 | 27 December 18:28 to 28 December 01:29 | `6e3c83ef` |
| `release` | Quixote 0.5.1 | 27 December 09:39 to 27 December 15:39 | `a76e5057` |
| `main` | Quixote 0.6.0, commit `4bed95e7` | 27 December 21:05 to 27 December 23:26 | `4bed95e7` |
| `own-build` | Quixote 0.6.0, commit `f403a6a8`, which we built ourselves | 27 December 16:00 to 27 December 18:17 | `f403a6a8` |
| `control` | DuckDB 2.0.1, again, to see whether the machine became faster or slower | 25 December 11:12 to 28 December 04:08 | `726266f9` |

**Why the rounds of 25 December do not count.** The laptop was faster on 27 December: DuckDB took 4 to 8% less time with the same files and
settings. Both versions of Quixote ran only on that day. To compare them with rounds of the 25th would favor Quixote, so we measured
the other engines again on the 27th, and the page has only those rounds. Those of the 25th are in `others-25-december`, with nothing left out.

**`own-build`** has Quixote 0.6.0 as we built it, with a newer compiler than the package. `main` has the package that users install, and the page
shows that one. [Why they differ](../../../investigations/2026-12-27-builds-and-commits).

We measured only while nobody used the laptop. If somebody came, the running result was given up and measured again later.
