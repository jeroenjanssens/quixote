# The set for Quixote 0.7.2, from 29 to 31 December 2026

[How we benchmark](https://github.com/kenn-io/quixote/blob/main/docs/benchmarking.md) says how we measure. Nothing in the result files is changed.
The laptop is complete. The server and the mini-PC follow.

| | |
| --- | --- |
| Quixote | 0.7.2, the package on PyPI, commit `0b897f46` |
| DuckDB | 2.0.1, and the development build 2.1.0.dev2612211253 |
| ClickHouse local | 26.12.11.7 |
| DataFusion | 56.0.0 |
| Polars | 2.2.0 |

Every engine runs in its newest stable release of 29 December 2026. In each machine's directory, `quixote/` has Quixote, `others/` has the other engines, and `control/`
has one round of DuckDB with its cache from time to time, which shows whether the machine is as fast as before. The page does not use `control/`.

## The laptop

`m5max/` is from one night, 21:51 UTC on 30 December to 07:21 UTC on the 31st. The engines ran in turns: one round of all of them, and then the next.

- **Rounds.** Three rounds of everything. Where the first three were more than 5% apart, that engine ran two more. All of them count.
- **The package.** It is from the workflow run that built the release, before the release was out. The 27 files in it are the same as in the package on PyPI, byte for byte.
  The results name commit `89a8a3dd` for Quixote, which is the last one of the release's pull request, and has the same source.
- **ClickHouse at the beginning.** Its first two warm sessions on TPC-H SF 100 are the slowest: 70.5 and 59.0 s over the `v1` files, and then 51.5, 51.6 and 51.3 s. Over
  the `v2` files it was 50.7 and 50.3 s, and then 46.6, 45.5 and 45.0 s. Nearly all queries took longer. The other engines ran in the same hours, and their first rounds are at most 10% above
  the later ones. We do not know the reason.
- **ClickHouse, Q5.** One run of 30 over the `v2` files and the `v1` files of SF 100 took 101.5 s, and the others about 7 s.
- **ClickHouse and its last version.** 26.12.11.7 takes longer on this laptop than 26.12.9.19 over the `v2` files of TPC-H.
  [We ran both in turns](../../investigations/2026-12-31-clickhouse-26.12.9-and-26.12.11-on-a-laptop).
- **Other programs** used 0.1 to 0.3 processors in the median, and 1.2 to 1.3 during SF 1. The files named `.failed.json` are runs with more beside them. We measured those again.
