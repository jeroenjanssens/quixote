---
type: Explanation
title: "CSV and the command line"
description: "Contracts for reading and writing CSV and for the quixote command-line program."
generated: { by: claude-code/claude-opus-5-5, at: "2026-12-29T14:00:00Z" }
---

# CSV and the command line

Status: proposed 2026-12-29, for the goal in
[CSV and the command line](../development-goal.md#csv-and-the-command-line).
This page holds the contracts. The code may change freely behind them.

## What already exists

The SQL engine needs little for csv-cli-bench. Its 30 queries over data, run
through `Session::Sql` on tables registered from Arrow, give DuckDB's answers
for all but `SELECT * RENAME`. What is missing is reading CSV, writing CSV and
a program. Quixote has no CSV code. A quoted path in `FROM` is read as Parquet,
and `COPY` writes only Parquet and Vortex.

The engine offers three seams, and this design uses them as they are:

- A **`ScanPlan`** (`src/scan.h`) gives a query parallel contexts that each
  claim part of the input and return batches with source ordinals. The series
  scan (`src/series.cc`) is the smallest one, and the Parquet scan the largest.
- A **`QuerySink`** (`src/sink.h`) prepares batches on several contexts and
  writes them on one ordered I/O context. The Parquet writer uses it.
- **`FileFormatSqlHooks`** (`src/sql/catalog.h`) give a format
  `read_<format>(...)`, registered file tables and `COPY ... (FORMAT <format>)`.

## Prior work

The design copies decisions from these, and the reasons are given where they
are used.

- **RFC 4180** defines quoting. Python's `csv` module defines what lenient
  readers do with what RFC 4180 does not allow, such as a stray quote in an
  unquoted field. Most CSV in the wild was written by programs that follow one
  of the two.
- **HyPer's Instant Loading** (Mühlbauer et al., PVLDB 6(14), 2013) loads CSV
  at wire speed by splitting the input into chunks that threads parse at once,
  finding delimiters with SIMD, and deserializing only what is needed.
- **ParPaRaw** (Stehle and Jacobsen, PVLDB 13(5), 2020) runs the CSV state
  machine over each chunk from every possible start state at once, and then
  composes the results in order. The quoted state of every chunk follows
  exactly, so quoted line breaks need no serial pass and no guess.
- **Speculative parsing** (Ge et al., SIGMOD 2019) guesses a chunk's start
  state from field counts and verifies the guess later. It is cheaper than
  ParPaRaw when the guess is right, and needs a repair path when it is wrong.
- **simdjson** (Langdale and Lemire, VLDB Journal 2019) finds quoted regions
  with SIMD comparisons and a carry-less multiplication that turns quote bits
  into a mask. Langdale's `simdcsv` applies it to CSV.
- **DuckDB's CSV reader** sniffs the dialect and types from samples, reads in
  parallel, and has options for everything it sniffs. Its behavior is the one
  most users of a SQL engine expect, and it is the oracle of csv-cli-bench.
- **Arrow C++** and **Polars** split CSV at line breaks. Arrow falls back to a
  serial pass when values can hold line breaks, and Polars uses heuristics.
  Both show what to avoid.
- **zsv** and **xan** show how far a single-purpose C or Rust parser goes.
- For gzip, **zlib-ng** (zlib license) and **libdeflate** (MIT) are the fast
  inflaters, and **rapidgzip** decompresses one gzip stream in parallel.

## Reading

### Structure

The reader splits a file into chunks of a few MiB. A context claims the next
chunk and runs the tokenizer over it twice: once as if the chunk starts
outside quotes, and once as if it starts inside. Each run records the row ends
it finds and the state at the end of the chunk. Chunks are resolved in file
order: the first starts outside quotes, and each next one starts in the state
that its predecessor ended in. Only the run with the right start state is kept.

This is ParPaRaw's exact method, limited to the two states that decide where
a row ends. It never guesses, so a quoted line break at any place in any chunk
gives the right rows. The cost of the second run is measured. If it matters,
the next step is to record both runs in one pass of the SIMD classifier, which
already has both quote masks, since one is the complement of the other.

The tokenizer treats `"` as the quote and `""` inside quotes as one quote
character, unless the dialect says otherwise. `\n`, `\r\n` and a lone `\r` all
end a row. A row can span any number of chunks: a chunk without a row end
passes its whole length on to the next row.

### Dialect

The sniffer reads a sample from the start of the file. It chooses:

- the **delimiter**, among `,`, `;`, tab and `|`, as the one that gives the
  most rows with the same number of fields, and then the most fields;
- the **quote**, `"`, and the **escape**: `""` or a backslash;
- the **header**: the first row is a header unless its values have the types of
  the column below them while some other row of the sample does not, as in
  DuckDB;
- a leading UTF-8 **BOM**, which is removed, and an Excel `sep=;` first line,
  which sets the delimiter and is skipped.

Every choice can be given as an option, and an option wins over the sniffer.

### Types

Each column gets the narrowest of these types that all of its sampled values
fit, ignoring NULLs:

1. `BOOLEAN`: `true` or `false`, in any case.
2. `BIGINT`: an optional sign and digits that fit 64 bits.
3. `DOUBLE`: a decimal number with an optional exponent, or `inf`, `nan`.
4. `DATE`: `YYYY-MM-DD`.
5. `TIMESTAMP`: a date, `T` or a space, a time with optional fraction, and an
   optional `Z` or offset. With a zone the type is UTC.
6. `VARCHAR`: everything else.

A column without any value in the sample is `VARCHAR`. Quoted values have the
same types as unquoted ones, because many writers quote every field. Spaces
around a value are ignored when a typed column parses it, and kept in text.

The sample is the start of the file and a number of windows spread across
it. A window starts after a row end that the structure pass found, so it never
starts inside a quoted field. The sample is a bound on the planning cost, not
a proof. When a value does not fit the chosen type later, the query fails
with an error that names the file, line, column and value, and says which
option fixes it: `types={'column': 'VARCHAR'}` or `all_varchar=true`. The query
schema is fixed when the query is planned, so the reader cannot widen a type
after it has delivered rows.

### NULLs and text

- An unquoted empty field is NULL. A quoted empty field (`""`) is an empty
  text, and NULL in a typed column.
- In a column whose other values are typed, `NA`, `N/A`, `NULL`, `null`,
  `None` and `NaN` (for `DOUBLE`, a NaN) are NULL. Text columns keep them as
  text. The option `null='...'` replaces the whole list.
- Text must be valid UTF-8. Invalid UTF-8 is an error with the line number, and
  `encoding='latin-1'` reads the file as Latin-1. A UTF-16 BOM is an error that
  says the file is UTF-16.
- NUL bytes are kept in text.

### Ragged rows and stray quotes

- A row with fewer fields than the header is padded with NULLs.
- A row with more fields is an error with its line number. With
  `strict=false` the extra fields are dropped.
- A blank line is skipped.
- A quote inside an unquoted field (`5" pipe`) is part of the text, and so is
  text after a closing quote (`"a"b` reads `ab`), as in Python's `csv`.
- A quote that is still open at the end of the file is an error that names the
  line where it opened.
- An empty header name becomes `column<n>`, with `n` its position from 1. A
  name that comes again gets `_1`, `_2` and so on, as in DuckDB.
- A header with no rows gives no rows, and its columns are `VARCHAR`. An empty
  file is an error.
- `comment='#'` skips lines that start with `#`. Comments are off by default.

### The scan

The CSV scan is a `ScanPlan`. Each context claims chunks in order and
returns batches whose ordinals are their first row's number in the file, so a
query that keeps file order, such as `LIMIT 10` without `ORDER BY`, gets the
first rows of the file. A context converts only the columns that the
projection uses. A scan with no columns, as for `count(*)`, runs only the
structure pass. A filtered scan converts the filter's columns first and the
others only for rows that pass. When the caller may stop, as with `LIMIT`, the
scan claims no further chunks once enough rows are delivered.

Rows are numbered in file order across chunks, which requires that a chunk's
row count is known before its rows are delivered. Chunks are therefore
resolved in order, and a context that has parsed a chunk whose predecessor is
not resolved yet works on its next chunk or waits without holding a CPU
worker. Resolving is cheap: it reads one state and one count per chunk.

Memory follows the engine's rules: every buffer is charged to the query's
budget, and a chunk's raw bytes are released once its rows are converted.
Reading a file uses the runtime's I/O. Whether `mmap` or `pread` is faster for
page-cached files is measured, not assumed.

### Gzip

A file that starts with the gzip magic bytes is inflated in one stream. The
inflated bytes feed the same chunked parse. Several gzip members in one file
are read one after another, and each member's CRC and length are checked.
Which inflater to use is chosen by measurement: the existing DEFLATE decoder
of the Parquet reader, made to stream, or a vendored zlib-ng or libdeflate.
Parallel inflation is a later experiment.

## Writing

The CSV writer is a `QuerySink`. Its preparation contexts format batches into
bytes in parallel, and the ordered I/O context writes them in the query's
order. No context does per-row work while it holds a lock.

- The header is written first, also when the result has no rows.
- Text is quoted only when it holds the delimiter, a quote, `\r` or `\n`, or
  starts or ends with a space. A quote in quoted text is doubled.
- NULL is an empty unquoted field. An empty text is `""`. The two read back
  as they were written.
- `DOUBLE` and `REAL` use the shortest form that reads back as the same value
  (`std::to_chars`): `24.14` stays `24.14`. Infinities are `inf` and `-inf`,
  and NaN is `nan`.
- Integers, decimals, booleans (`true`, `false`), dates (`YYYY-MM-DD`), times
  and timestamps (ISO 8601 with a space, and `+00` for a time zone) are
  written as Quixote casts them to text.
- A struct, list or map column is an error that names the column.

`COPY ... TO 'file.csv'` chooses CSV by its extension, and
`(FORMAT CSV, HEADER false, DELIMITER ';')` sets the options. A file is
written to a temporary name and renamed when the query succeeds, as Parquet
files are.

## Public interfaces

- **C++**: `include/quixote/csv.h` declares `ScanCsv(session, path or paths,
  CsvReadOptions)`, `WriteCsv(query, path or OutputFile, CsvWriteOptions,
  ExecutionOptions)` and `EnableCsvSql(session)`. The library is `quixote_csv`.
  It is built by default, has no dependency, and is installed with the SDK.
- **SQL**: `read_csv(path, delim, header, quote, escape, null, types,
  all_varchar, strict, comment, encoding, sample_size)`. A quoted path in
  `FROM` chooses its format by extension: `.csv`, `.tsv`, `.txt` and their
  `.gz` forms are CSV, and `.parquet` is Parquet. A path with no known
  extension is Parquet if it starts with `PAR1`, and CSV otherwise. Globs read
  several files as one table, and their schemas must agree.
- **Python**: `qe.scan_csv(path, **options)` and `Query.sink_csv(path,
  **options)`, with the same options as SQL.
- **ADBC**: CSV is available through SQL.

## The command-line program

`quixote` takes SQL and nothing else:

```sh
quixote -c "SELECT count(*) AS n FROM 'data.csv'"
quixote script.sql
echo "SELECT 1" | quixote
```

- It runs every statement. Each statement that returns rows writes them to
  stdout as CSV with a header, unless `--format tsv|json|table` says otherwise.
  `-o file` writes there instead, in the format of its extension.
- `--threads`, `--memory-limit` and `--spill-dir` set the runtime, and so do
  `QUIXOTE_THREADS`, `QUIXOTE_MEMORY_LIMIT` and `QUIXOTE_SPILL_DIR`. By
  default the program uses the host's CPUs (with their affinity and cgroup
  limits), the host's memory limit, and a private spill directory under
  `$TMPDIR` that it removes when it exits.
- An error goes to stderr, and the exit status is 1. A wrong argument exits
  with 2. When stdout is a closed pipe, the query is cancelled and the program
  exits with status 0 and no message, as `head` expects.
- `--version` prints the version, and `--help` the options.

The program is one native executable: static on Linux, with the system's
libc++ on macOS. The wheel puts that executable in its scripts, so it starts
without Python.

### Startup

The budget is 1.0 ms above `/usr/bin/true`. Measured on 2026-12-29 on an
Apple Silicon Mac, a program linked with the core takes 1.3 ms to load and
exit, 1.6 ms to answer `SELECT 1` with one worker thread, and 2.1 ms with the
host's default of 14 threads, against 0.7 ms for `/usr/bin/true`. So:

- The thread pool starts its workers when work first needs them, not when the
  runtime is made. This changes a shared path, so its effect on context
  switches and on TPC-H and ClickBench is measured before and after.
- The program does not use iostreams and adds no static initializers.
- Loading cost is measured as page faults and kept from growing.

## What is left out

- Writing compressed CSV, reading other compressions than gzip, and reading
  from URLs.
- Parallel gzip inflation.
- Widening a type during a query.
- Dialects with multi-byte delimiters or quotes.
- A configuration file or an interactive shell for the program.
