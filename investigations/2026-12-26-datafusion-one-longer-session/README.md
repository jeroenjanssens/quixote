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
about that on 24 December. Since 25 December we do, on our Linux machines.

## A smaller one at 8 threads

The third of three sessions with the `v2` files at 8 threads took 104.8 s, and the others 98.9 s and 99.6 s. Q21 took 3.0 s longer than
the middle one of the three, Q18 1.7 s and Q09 0.5 s; every other query was within 0.1 s. So the same queries can differ
between sessions at another thread count, too. `rounds.json` does not have these sessions. They are in the set of the server.

## What we do with it

We keep the round, because we leave no round out. The page shows the median over all runs of the four rounds, which this
one hardly changes. We say nothing about DataFusion with it: it is one session, on our server.

`rounds.json` has every run of every query in the four sessions, and in the four with the `v1` files.
