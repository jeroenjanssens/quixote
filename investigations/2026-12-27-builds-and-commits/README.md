# Do our builds stand for the package, and for later code?

The benchmarks page shows Quixote 0.6.0 as a build of our own on the server and the mini-PC, made from commit `f403a6a8`,
a few changes before the version was complete. A user installs a package that our workflow builds with another compiler.
We compared them, to know what our numbers say about the package. All runs are warm sessions of Quixote SQL with opened scans, and the
builds took turns. Each total is the sum of the median of all timed runs of each query.

## The measured commit and a later one

ClickBench on the server (dual 64-core EPYC 7763, 64 threads on one socket), both built with GCC 15.2 and `-O2`, three rounds of each:

| Files | `f403a6a8` | `4bed95e7` | Difference |
| --- | ---: | ---: | ---: |
| `v1` | 5.00 s | 4.98 s | -0.3% |
| `v2` | 5.75 s | 5.74 s | -0.2% |

`4bed95e7` adds a limit for the work of planning (#1089, #1098) and repairs a wait without end (#1103). The raw results are in
`server-commits/`.

## The engine of the release

`c7b0bd4e` has two more changes: a faster way to compute several quantiles (#1107), and the repair of a crash without memory (#1108). We compared it with `4bed95e7` in
the same way, on the server at 64 threads:

| Data | Rounds of each | `4bed95e7` | `c7b0bd4e` | Difference |
| --- | ---: | ---: | ---: | ---: |
| TPC-H SF 100, `v1` | 2 | 9.63 s | 9.63 s | +0.0% |
| TPC-H SF 100, `v2` | 2 | 5.61 s | 5.64 s | +0.5% |
| ClickBench, `v1` | 4 | 5.00 s | 5.00 s | +0.0% |
| ClickBench, `v2` | 4 | 5.73 s | 5.76 s | +0.5% |

Two queries took more than 5% longer with `c7b0bd4e` in every round:

- **TPC-H Q2 on `v2`:** 104 and 103 ms, against 95 and 95 ms. In seven earlier sessions the older code had 100 to 111 ms, so this is within what we see from session to session.
- **ClickBench Q23 on `v2`:** 127 to 140 ms, against 119 to 126 ms. In eleven earlier sessions the older code had 120 to 128 ms. So it may be about 5 ms slower. We do not know why, and the two
  changes have nothing to do with this query.

The raw results are in `server-release/`. A file that ends in `.failed.json` is from a session beside which another program was busy; we repeated it.

## Our build and the package on the server

Two rounds of each at 64 threads. The package has GCC 14.2 and `-O3`:

| Data | Our build | Package | Difference |
| --- | ---: | ---: | ---: |
| TPC-H SF 100, `v1` | 9.60 s | 9.49 s | -1.2% |
| TPC-H SF 100, `v2` | 5.69 s | 5.54 s | -2.7% |
| ClickBench, `v1` | 4.99 s | 4.92 s | -1.5% |
| ClickBench, `v2` | 5.76 s | 5.72 s | -0.8% |

Our build is from `4bed95e7`, and the package from the commit before it, `175095ca`. The raw results are in `server-package/`.

## Our build and the package on a Mac

Two rounds of each on an Apple M5 Max with 18 threads. Our build has Apple clang 21 and `-O2`, and the package Apple clang 17 and `-O3`:

| Data | Our build | Package | Difference |
| --- | ---: | ---: | ---: |
| TPC-H SF 100, `v1` | 16.70 s | 18.63 s | +11.6% |
| TPC-H SF 100, `v2` | 10.67 s | 10.88 s | +1.9% |
| ClickBench, `v1` | 6.23 s | 6.40 s | +2.7% |
| ClickBench, `v2` | 5.94 s | 6.19 s | +4.3% |

Our build is from `f403a6a8`, and the package from `175095ca`. The page shows the package for this machine. The raw results are in `laptop-package/`.

**The compiler makes the difference, and not its flags.** TPC-H SF 100 with the `v1` files on the same laptop, two rounds of each build. In a
round each query runs once untimed and three times timed, and the total is the sum of the medians:

| Build | Round 1 | Round 2 |
| --- | ---: | ---: |
| 0.6.0, package | 18.42 s | 18.03 s |
| 0.6.0, clang 17, `-O3` | 17.86 s | 17.93 s |
| 0.6.0, clang 17, `-O2` | 18.13 s | 17.92 s |
| 0.6.0, clang 21, `-O3` | 16.29 s | 16.28 s |
| 0.6.0, clang 21, `-O2` | 17.19 s | 16.35 s |
| 0.5.1, package | 18.97 s | 18.98 s |
| 0.5.1, clang 21, `-O2` | 17.38 s | 17.46 s |

With `-O3` the newer compiler takes 9% less time. The package of 0.5.1 had the same loss.

**One file is behind it.** On a Mac mini with an M2 we built Quixote with clang 17, and took only the object file of
`src/parquet/zstd_decompress_block.c` from clang 21. TPC-H SF 1 with 4 threads, all with `-O2`, two rounds of each:

| Build | Round 1 | Round 2 |
| --- | ---: | ---: |
| clang 17 | 783 ms | 784 ms |
| clang 17, with this file from clang 21 | 708 ms | 707 ms |
| clang 21 | 705 ms | 703 ms |

Each `suite.json` names the commit of the scripts that measured. In the two folders called `package` that is not the commit of the
package, which we installed beside them.

`mac-compilers.jsonl` and `mac-one-file.jsonl` have one line for each build and round, with the fastest and the median run of each query in
milliseconds.
