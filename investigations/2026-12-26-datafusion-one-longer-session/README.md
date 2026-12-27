# One longer session of DataFusion on TPC-H SF 100

We measured DataFusion 56.0.0 in four warm sessions on the `v2` files with 64 threads of the server.
Three of them took 23.5 to 23.8 s for the 22 queries. The second one took 27.2 s. We looked for the
reason in what we had recorded, and did not find it. We did not measure again for that.

Five queries make up the difference. Each time is the median of three runs in one session:

| Query | Round 1 | Round 2 | Round 3 | Round 4 |
| --- | ---: | ---: | ---: | ---: |
| Q9 | 4.15 s | 4.24 s | 3.63 s | 3.77 s |
| Q10 | 1.41 s | 1.45 s | 1.36 s | 1.35 s |
| Q18 | 2.37 s | 3.83 s | 2.33 s | 2.37 s |
| Q21 | 3.03 s | 4.21 s | 3.06 s | 3.00 s |
| Q22 | 0.26 s | 0.75 s | 0.26 s | 0.26 s |
| All others | 12.59 s | 12.68 s | 12.82 s | 12.79 s |

## What was the same

- **The files.** They were in memory. DataFusion read nothing from the disk in any of the four sessions, and
  the page cache of the system had the same size in all of them.
- **Memory.** About 90 GB were free during the longer session, no less than during the others. The
  system has no swap, and it did not have to take memory back from anyone.
- **Other programs.** They used half a second of processor time on the same socket during the whole session.
  The other socket was almost idle, and busier during rounds 3 and 4.
- **Settings of the system**, such as the clock and the rules for large memory pages.

## What was different

The queries that mostly read and filter took the same time as in the other rounds. The five in the table build
large hash tables or groups. In the longer session Q18 and Q21 used about a fifth more processor
time, and all of them kept fewer cores busy: 18 instead of 42 in Q22.

That could come from how the system hands out memory, for example large pages. We recorded nothing
about that on 24 December. Since 25 December we do, on our Linux machines, and the section below has what we saw.

## Later sessions point to large memory pages

Since 25 December, 11:17 UTC, we count the large pages of 2 MB that the system hands out during a session (`thp_fault_alloc`
in `large-pages.json` beside the results). These are all warm sessions of DataFusion on TPC-H SF 100 that have this count, and a
second session beside them:

| Files | Threads | Round | Total (s) | Q21 (s) | Q18 (s) | Large pages |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `v2` | 8 | 1 | 104.8 | 15.9 | 12.7 | 113,909 |
| `v2` | 8 | 2 | 99.6 | 12.9 | 11.0 | 172,063 |
| `v2` | 8 | 3 | 98.9 | 12.9 | 11.0 | 183,441 |
| `v1` | 8 | 1 | 134.7 | 18.5 | 13.7 | 139,058 |
| `v1` | 8 | 2 | 131.7 | 16.4 | 12.1 | 173,644 |
| `v1` | 16 | 1 | 71.1 | 9.7 | 7.0 | 124,175 |
| `v1` | 16 | 2 | 69.0 | 8.6 | 6.3 | 143,483 |
| `v2` | 16 | 1 | 53.2 | 6.9 | 5.7 | 151,444 |
| `v2` | 16 | 2 | 53.3 | 6.8 | 5.8 | 144,241 |

Where the counts differ by more than a tenth, the session with fewer large pages took longer, and Q21 and Q18 most of all. These
are the queries that were slow in the session with 64 threads. The system never failed to hand out a large page
that was asked for (`thp_fault_fallback` is 0 everywhere).

That fits, but it proves nothing: we changed nothing on purpose to test it, and we have no count for the session with 64 threads.

## What we do with it

We keep the round, because we leave no round out. The page shows the median over all runs of the four rounds, which this
one hardly changes. We say nothing about DataFusion with it: it is one session, on our server.

`rounds.json` has every run of every query in the four sessions, and in the four with the `v1` files.
