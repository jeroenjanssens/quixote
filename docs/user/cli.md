---
type: Guide
title: "Command line"
description: "Query CSV and Parquet files from a shell with the quixote program."
generated: { by: claude-code/claude-opus-5-5, at: "2026-12-30T12:00:00Z" }
---

# Command line

Installing the Python package also installs the `quixote` program, which runs
SQL from a shell without Python. The C++ SDK has it in its `bin` folder.

## Run a query

Run `examples/cli_csv.sh` to group a CSV file, count the rows of a gzip stream,
write a TSV file with `COPY`, and stop early in a pipe.

```sh
--8<-- "examples/cli_csv.sh"
```

The statements come from `-c`, from a file, or from stdin:

```sh
quixote -c "SELECT count(*) AS n FROM 'data.csv'"
quixote report.sql
quixote < report.sql
```

The program runs the statements in order. Each one that returns rows writes
them to stdout as CSV with a header, one table after another. Write other
formats, or to a file, with `COPY (query) TO 'out.parquet'`.

It reads what [SQL](sql.md) reads: CSV, gzip CSV and Parquet files, globs such
as `'logs/*.csv'`, and `'/dev/stdin'` for a pipe. [CSV](csv.md) explains how
messy files are read.

## Options

| Option | Variable | Default |
|---|---|---|
| `--threads N` | `QUIXOTE_THREADS` | the CPUs the program may use |
| `--memory-limit SIZE` | `QUIXOTE_MEMORY_LIMIT` | 80% of the host's memory |
| `--spill-dir DIR` | `QUIXOTE_SPILL_DIR` | a folder under `$TMPDIR`, removed at exit |

`SIZE` is a number of bytes or a size such as `512MiB` or `8GB`. A query may
use up to half of it while the computer has enough free memory, and otherwise a
quarter. A sort, join or grouping that needs more writes temporary files to the
spill folder. `--version` prints the version, and `--help` the options.

## Exit status

| Status | When |
|---|---|
| 0 | every statement ran, also when the reader of stdout stopped early, as `head` does |
| 1 | a statement failed; the message is on stderr, and later statements do not run |
| 2 | a wrong option or argument |
| 130 | interrupted with Ctrl-C |

Rows that a statement wrote before it failed stay written. When the reader of
stdout stops, the program cancels the query and exits quietly.
