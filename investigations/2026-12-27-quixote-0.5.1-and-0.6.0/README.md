# Quixote 0.6.0 against 0.5.1

How much less time does 0.6.0 take than 0.5.1, and what got slower? Measured on December 27 and 28, 2026, on a
quiet dual 64-core EPYC 7763 server, over two kinds of Parquet files.

| Suite | Files | Threads | 0.5.1 | 0.6.0 | Less time | Rounds | Spread 0.5.1 | Spread 0.6.0 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| TPC-H SF 10 | `v1` | 1 | 38.3 s | 38.0 s | 1% | 3 | 0.2% | 0.2% |
| TPC-H SF 10 | `v1` | 8 | 5.21 s | 5.03 s | 4% | 4 | 0.5% | 0.2% |
| TPC-H SF 10 | `v1` | 128 | 2.13 s | 1.39 s | 35% | 5 | 4.0% | 1.6% |
| TPC-H SF 10 | `v2` | 1 | 39.0 s | 13.4 s | 66% | 3 | 0.1% | 0.5% |
| TPC-H SF 10 | `v2` | 8 | 5.28 s | 1.90 s | 64% | 4 | 0.1% | 0.4% |
| TPC-H SF 10 | `v2` | 128 | 2.11 s | 1.43 s | 32% | 5 | 2.0% | 3.4% |
| TPC-H SF 100 | `v1` | 1 | 403.8 s | 392.7 s | 3% | 1 |  |  |
| TPC-H SF 100 | `v1` | 8 | 54.4 s | 50.9 s | 6% | 2 | 0.1% | 0.2% |
| TPC-H SF 100 | `v1` | 128 | 17.5 s | 7.76 s | 56% | 3 | 1.7% | 0.6% |
| ClickBench | `v1` | 1 | 199.2 s | 141.5 s | 29% | 1 |  |  |
| ClickBench | `v1` | 8 | 30.2 s | 20.4 s | 33% | 2 | 0.6% | 0.5% |
| ClickBench | `v1` | 128 | 13.0 s | 5.47 s | 58% | 3 | 1.9% | 1.5% |
| ClickBench | `v2` | 1 | 237.5 s | 137.1 s | 42% | 1 |  |  |
| ClickBench | `v2` | 8 | 41.1 s | 20.7 s | 50% | 2 | 1.1% | 0.8% |
| ClickBench | `v2` | 128 | 25.7 s | 6.61 s | 74% | 3 | 1.6% | 6.4% |

The spread is the slowest round less the fastest one, in percent of the median. A total with one round has none.

Each answer was compared with a checked one in the first round of each part. All 998 are right, and no query wrote
to disk.

## What was compared

Both versions are the wheels for CPython 3.14 on x86-64 Linux, built with GCC 14.2.1:

| Version | Where from | SHA-256 |
| --- | --- | --- |
| 0.5.1 | PyPI | `f34018ac26558a43edfb373882e57031894c1f88a7b92f06696f5e11112e2f11` |
| 0.6.0 | commit `4bed95e738982226049b76664ff9f8ba8155d4ba`, [build 52164271171](https://github.com/kenn-io/quixote/actions/runs/52164271171) | `8d491f4ae128be0d5564b966ae9097c6fc8e1c96e210e1da9a9bef7e2c6ebc7c` |

The second wheel was made before the release and still calls itself 0.5.1. The released 0.6.0 has a sum of its own.

**Files.** The same rows in two forms, all compressed with zstd and in memory before the first run.

- `v1`: columns of numbers with many different values are stored plainly. DuckDB 2.0.1 wrote the TPC-H files and
  PyArrow 26 those of ClickBench, 99,997,497 rows in 100 files.
- `v2`: such columns are stored as the differences between neighboring numbers (`DELTA_BINARY_PACKED`), and long texts
  apart from their lengths (`DELTA_LENGTH_BYTE_ARRAY`). A preview of DuckDB 2.1 (v2.1.0-alpha62493) wrote them.

**Settings.** The defaults of both versions for this machine: 299 GiB for the runtime, 75 GiB for a query, no directory
for temporary files. `threads` is `cpu_threads`. Up to 64 threads ran on the cores and the memory of one socket, 128
threads on both sockets with the memory spread over both.

## How a number comes about

- Each query gets a runtime of its own and runs once before anything counts. Then it runs one to three times, and the
  fastest run is the result of the round. The time contains planning, execution and the conversion to a PyArrow table.
- The versions take turns, and the order changes from round to round.
- A total is the sum over all queries of the median over the rounds.
- **With 1 thread, TPC-H SF 100 and ClickBench have a single round**, because it takes 11 to 27 minutes. That is enough
  for the totals. A single query there is only a hint.
- ClickBench over `v2` with 128 threads: the first round ran half an hour before the other two, because other work had
  the server in between. All other rounds of a row ran one after the other.

## What got slower

- **TPC-H SF 10 with 128 threads, in every round:** query 22 over both kinds of files (49 to 62 ms over `v1`, 46 to 52 ms
  over `v2`), and query 16 over `v2` (58 to 74 ms). Slower at the median, but not in every round: query 16 over `v1`,
  query 11 over `v2`, and ClickBench query 7 over `v1` (counted from 0).
- **Small statements take longer to plan.** Five statements over tables of 1,000 rows take 419 instead of 366
  microseconds together with one thread. Planning takes 184 instead of 140.
- **ClickBench query 35 with one thread** takes 9.1 instead of 0.7 GiB of memory and 3.8 instead of 2.4 s over `v1`. That
  needs a very large memory limit, such as the 75 GiB here. In a separate test on another machine it did not happen with 20 GiB
  or less, nor with two or more threads.

## Files here

| File | One line for each |
| --- | --- |
| `runs.jsonl` | query, version, thread count and round. `runs` has all timed runs; `peak_working_bytes` is the most memory that the queries of the runtime used. |
| `rounds.jsonl` | round of a suite: how long it took, and how much other work ran on the same cores (`other_work_cores`, measured for half a second before the round). |
| `small-statements.jsonl` | small statement, version, thread count and round, in microseconds. A round is the least of 40 medians of 60 runs. |
| `compiler.jsonl` | as `runs.jsonl`, with 64 threads: the wheel of 0.6.0 against our own build of the same commit with GCC 15.2 and `-O3`, which took about 1% less time. It is a control, and not in the table. |

The measuring script wrote other field names, and the paths of the server. Both are replaced here. No measured value was
changed.

This gives the table above:

```python
import collections, json, statistics

times = collections.defaultdict(list)
for line in open("runs.jsonl"):
    run = json.loads(line)
    row = run["suite"], run.get("scale_factor", ""), run["files"], run["threads"]
    times[row, run["version"], run["query"]].append(min(r["wall_ms"] for r in run["runs"]))
totals = collections.Counter()
for (row, version, query), rounds in times.items():
    totals[row, version] += statistics.median(rounds) / 1000
for row in sorted({row for row, version in totals}, key=str):
    old, new = totals[row, "0.5.1"], totals[row, "0.6.0"]
    print(*row, f"{old:.2f} s, {new:.2f} s, {1 - new / old:.0%} less")
```
