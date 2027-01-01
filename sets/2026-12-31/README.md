# The set for Quixote 0.7.2 and 0.8.0, from 29 December 2026 to 1 January 2027

[How we benchmark](https://github.com/kenn-io/quixote/blob/main/docs/benchmarking.md) says how we measure. Nothing in the result files is changed.
Version 0.8.0 came out while we measured 0.7.2. So the laptop has 0.7.2, and the server and the mini-PC have 0.8.0. Two parts follow:
the first runs of ClickBench on the server, and TPC-H SF 100 on the mini-PC.

| | |
| --- | --- |
| Quixote | the packages on PyPI: 0.7.2, commit `0b897f46`, on the laptop, and 0.8.0, commit `3f960bec`, on the server and the mini-PC |
| DuckDB | 2.0.1, and the development build 2.1.0.dev2612211253 |
| ClickHouse local | 26.12.11.7 |
| DataFusion | 56.0.0 |
| Polars | 2.2.0 |

Every engine runs in its newest stable release of 29 December 2026. In each machine's directory, `quixote/` has Quixote, `others/` has the other engines, and `control/`
has one round of DuckDB with its cache from time to time, which shows whether the machine is as fast as before. The page does not use `control/`.

## The server

`epyc-7763/` has TPC-H SF 100: warm sessions with 64, 32, 16 and 8 threads, and first runs with 64. Quixote 0.8.0 is from 1 January, 01:05 to 08:43 UTC. The other engines with 64 threads, and
ClickHouse with fewer, are from 29 to 31 December.

- **DuckDB, its development build, DataFusion and Polars with 32, 16 and 8 threads** are the rounds of 24 to 28 December in [`sets/2026-12`](../2026-12), with the same versions. ClickHouse ran again,
  because its version is new. [`older-results.json`](../../older-results.json) lists the results there that no longer count.
- **The control.** DuckDB with its cache ran once before and once after each part. In warm sessions it took between 0.1% less and 1.0% more time than the results here. So the server was, if anything, a little
  slower for Quixote. With 64 threads and the `v1` files both of its runs came after Quixote, because other programs had disturbed the first tries before it.
  In first runs it was between 0.3% less and 0.4% more. One result came after its last run there, the third round of the plans with the `v2` files, because other programs had disturbed it before.
- **ClickHouse, Q9 with 16 threads and the `v1` files.** Two of five sessions took 88.8 and 88.9 s, and the others 77.4 to 77.7 s. The difference is Q9 alone, 16.3 instead of 5.0 s. All five count.
- **DataFusion** ran a fourth round with 64 threads, because its first three were more than 5% apart.
- **Other programs** used 0.1 processors beside Quixote in the median, and 0.2 at most, in both kinds of runs. Runs with more beside them were measured again.

**ClickBench** has warm sessions with 64, 32, 16 and 8 threads, all of Quixote and ClickHouse from 1 January, 09:00 to 12:33 UTC.

- **With 64 threads, all engines ran that morning.** The other engines had their rounds on 30 December already. Then the control missed its limit of 1%: over the `v1` files, ClickHouse took 2.0, 1.3 and 2.0% more
  time beside Quixote than in those rounds. So all of them ran again right after Quixote, from 10:37 to 11:09 UTC. We had decided before that only these rounds count, whatever they say.
  In the median of their rounds, they took between 0.5% less and 1.9% more time than on 30 December. Those are in `others-30-december/`, and [`older-results.json`](../../older-results.json) says why they do not count. They also have the
  comparisons with the engines' own clients and the counts of file reads, which we did not repeat. The pages take both from the mini-PC.
- **Quixote ran once more after the others,** to see whether the server had changed since. It took 0.6% less time over the `v1` files and 1.4% more over the `v2` files than in its own three rounds
  (`control/warm-64-quixote-again/`).
- **With 32, 16 and 8 threads,** Quixote and ClickHouse took turns, two rounds each. DuckDB, its development build and DataFusion keep their rounds of 24 to 28 December, with the same versions. DuckDB with its cache ran
  before and after each part, and took between 0.6% less and 0.2% more time than in those rounds.
- **Other programs** used 0.1 processors beside an engine in the median, and 0.3 at most.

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

## The mini-PC

`ryzen-ai-9-hx-370/` has ClickBench and TPC-H SF 10 and SF 1. The other engines are from the night of 29 to 30 December, in turns, beside Quixote 0.7.0, whose results are in
[the set before](../2026-12-29). Quixote 0.8.0 is from the night of 31 December to 1 January.

- **Rounds.** Three of everything. An engine whose rounds were more than 5% apart ran one more: Quixote SQL and ClickHouse on TPC-H SF 1, and DataFusion in first runs on ClickBench.
  ClickHouse's first runs on ClickBench ran again in turns with Quixote, and all six rounds count. The two nights are 0.2% apart.
- **The control.** DuckDB with its cache ran three more times beside Quixote, and on ClickBench ClickHouse did as well. In warm sessions on ClickBench they took
  between 0.5% less and 2.1% more time than the results here, on TPC-H between 0.1% and 2.1% more. So the machine was a little slower for Quixote than for the others, and no engine's place
  depends on that: the next one is at least 15% behind. In first runs they were within 1.6%, and on both sides.
- **DataFusion's second round of first runs on ClickBench with the `v2` files** took 51.0 s, and the others 43 s. It read 159 GB from the disk then, and DuckDB, ClickHouse and
  the development build of DuckDB read from the disk in the same half hour, too. We do not know what took the memory. The round counts like every other.
- **The machine** has no swap space since 28 December. It had 8 GB in the set of 0.6.0.
- **TPC-H SF 100** follows.
