# Quixote 0.6.0 against 0.7.0: raw records

Two comparisons on the same dual 64-core EPYC 7763 host on December 29, 2026, with the wheel of 0.6.0 from PyPI and the wheel of commit `36eec4c2243aa167f5f7b119dc35f9ece7bbfdcf`, which is 0.7.0 except for the version number.

- `quiet/`: 17:32 to 18:35 UTC. Other work used less than 2 of the 128 cores in every round. **The published figures come from here.**
- `loud/`: 15:14 to 16:27 UTC. Other work used 2 to 28 cores. It is only a check that the differences repeat. Do not use its absolute times.

Seconds for all queries of a suite, from `quiet/`:

| Suite | Threads | Later runs, 0.6.0 | 0.7.0 | First runs, 0.6.0 | 0.7.0 |
| --- | ---: | ---: | ---: | ---: | ---: |
| TPC-H SF 100 | 8 | 48.4 | 46.4 | 49.4 | 47.3 |
| TPC-H SF 100 | 64 | 8.83 | 8.50 | 10.5 | 10.0 |
| TPC-H SF 100 | 128 | 7.74 | 7.70 | 11.6 | 11.4 |
| ClickBench | 8 | 20.3 | 19.9 | 22.4 | 22.0 |
| ClickBench | 64 | 5.12 | 4.97 | 7.98 | 7.75 |
| ClickBench | 128 | 5.38 | 5.22 | 14.3 | 14.3 |
| ClickBench | 192 | 5.75 | 5.71 | 15.8 | 15.9 |

Both versions took turns in every round. The answers of the first round were compared with checked ones, and all are right. The [changelog of 0.7.0](https://quixote.sh/changelog/#faster-070) has the figures that we published. The wheel of 0.7.0 that was measured does not have [#1209](https://github.com/kenn-io/quixote/pull/1209), which was merged after it.

Files in both folders:

- `later.jsonl`: later runs, one process for a suite.
- `first.jsonl`: first runs, a new process for each query.
- `check.jsonl`: more rounds for single queries of ClickBench whose times looked different.
- `*.steps.jsonl`: one line for each round, with the cores that other work used. A round above 100 repeats the round with that number less 100, and then only the repeated one counts.
- `small.txt`: five small statements over tables in memory: version, threads, `RES`, statement, microseconds for the plan and for the run.

In the records, `runs` has one entry for each run: milliseconds, milliseconds of CPU time, voluntary context switches. A round counts with its fastest run, a query with the median over its rounds, and a suite with the sum over its queries. `cb` is ClickBench, numbered from 0. `cb1s` is ClickBench on both threads of each core of one processor. `peak` is in bytes, without the memory that the runtime keeps between queries.

These are not results of `suite.py`, so do not compare the seconds with those of the published benchmarks.
