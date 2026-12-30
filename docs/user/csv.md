---
type: Guide
title: "CSV"
description: "Read messy CSV files, gzip and pipes, and write CSV, from Python, SQL and C++."
generated: { by: claude-code/claude-opus-5-5, at: "2026-12-30T12:00:00Z" }
---

# CSV

Quixote reads and writes CSV in every build. In Python call `qe.scan_csv(path)`,
in SQL write `FROM 'file.csv'` or `read_csv('file.csv')`, and in C++ include
`<quixote/csv.h>` and link `Quixote::csv`. The options have DuckDB's names.

## Read a messy file

Run `examples/csv_messy.py`. It reads an export with a byte order mark,
semicolons, a quoted line break, `NA` for a missing number and a short row, keeps
the rows with a number, writes them as CSV, and sums a gzip copy from SQL.

```python
--8<-- "examples/csv_messy.py"
```

When you build the query, Quixote reads a sample of the file, at most 20,480 rows
or 1 MiB, and finds out:

- **The delimiter**: `,`, `;`, tab or `|`. A stray `;` in a note does not win
  over `,`. An Excel `sep=;` first line sets it too.
- **Quotes and escapes**: `"` quotes, and `""` inside quotes is one quote. A
  backslash escape is chosen only when the file needs it.
- **Whether there is a header**: yes when every column is text, or when the
  first row does not fit the types of the rows below it. A file of one row is a
  header without rows.
- **The type of each column**: `BOOLEAN`, `BIGINT`, `DECIMAL`, `DOUBLE`, `DATE`,
  `TIME`, `TIMESTAMP` or `VARCHAR`. A value never changes: `01234` stays text,
  and a large integer next to fractions makes the column text rather than lose
  digits.

Only the start of the file is sampled. A later value that does not fit its
column fails the query, with an error that names the line and the option that
reads it. `sample_size=-1` samples the whole file, and `types=` gives a column its
type.

Pass an option to decide any of these yourself: `delim=";"` (or `sep`), `quote`,
`escape`, `header=False`, `types={"zip": "VARCHAR"}` or `all_varchar=True`. An
option always wins over what the sample suggests.

Line endings may be LF, CR LF or CR, mixed in one file. A leading UTF-8 byte
order mark is dropped. Lines that start with a character are skipped with
`comment="#"`; comments are off by default.

## Missing values and ragged rows

- An empty field is NULL, quoted (`""`) or not. With `allow_quoted_nulls=False`
  a quoted empty field is empty text.
- In a column of numbers, dates or booleans, `NA`, `N/A`, `NULL`, `null`, `None`
  and a value of only spaces are NULL. In a text column they are text.
  `nullstr="-"` or `nullstr=["NA", "-"]` makes those the NULLs of every column.
- A row with fewer fields than the header gets NULLs in the others. A row with
  more fields is an error, or loses the extra fields with `strict_mode=False`.
- Text after a closing quote, as in `"x"y`, is an error, or reads `xy` with
  `strict_mode=False`.
- An empty header name becomes `column<n>`, with `n` its position from 0, and a
  repeated one gets `_1`, `_2` and so on, as in DuckDB.

## Errors

A value that does not fit its column, invalid UTF-8, an unclosed quote and a row
with too many fields fail the query. The message names the file and the line,
and for a value also the column and the options that would read it. Quixote
reads the file in parallel but reports the first such error in the file, so the
same file always fails at the same line, when the query reads every row.

Only the columns and rows a query uses are checked for values. A query that
skips a bad value, as `SELECT * FROM 'f.csv' LIMIT 10` skips the rows after the
tenth, does not fail on it. With a filter or a join before the `LIMIT`, how far
Quixote reads before it has enough rows depends on timing, so an error in a later
row may or may not be reported. The answer is never wrong. Text must be UTF-8. Read a file of another encoding
with `encoding="latin-1"`.

A row may be at most `max_line_size` bytes long, 64 MiB unless you give
another size, so a stray quote fails with the line where it opened rather than
running out of memory.

## Gzip, stdin and pipes

A file that starts with the gzip bytes is inflated as it is read, whatever its
name. Several gzip members in one file are read one after another. A gzip file
with a bad checksum, a wrong length, junk after its data or a missing end fails
with an error that says so.

`/dev/stdin`, a named pipe and `/dev/fd/3` are read in order as their writer
writes, gzip or not. Quixote samples the start when you build the query, so the
writer must stay until the query runs, and the query can run only once.

## Several files

Pass a list, a directory or a glob such as `data/*.csv` to `scan_csv`,
`ScanCsv` or `read_csv` to read the files one after another. A list keeps its
order, and a directory, which gives its `.csv` files, or a glob gives its files
sorted by path. In SQL, `FROM 'data/*.csv'` reads a glob as
CSV, but `FROM 'data/'` reads a directory as Parquet; write `read_csv('data/')`
for one of CSV files. The files must have the same column names. A column gets the type it
would get if the files were one file.

Keep a file unchanged while a query over it exists. A query fails if a file it
reads was changed after you built it. Build the query again to read the new
file.

## Write CSV

`query.sink_csv(path)` (also `write_csv`) writes the rows with a header,
`delim=` and `header=` change that, and `overwrite=True` replaces a file. In SQL,
`COPY (query) TO 'out.csv'` writes CSV, and so do paths that end in `.txt` or
`.tsv` (with a tab). `COPY ... (FORMAT CSV, HEADER false, DELIMITER '|')` sets the
format and options.

A value is quoted only when it has to be. NULL is an empty field and empty text
is `""`, so both read back as they were. Doubles are written in the shortest
form that reads back to the same double. A list or struct column is an error.

A query that fails leaves no new file. `sink_csv` keeps a file that is there
already unless you pass `overwrite=True`, but `COPY` replaces it unless you write
`(OVERWRITE false)`. The rows are written in their order as they are ready, so
`/dev/stdout` and a pipe get them while the query runs.

## C++

`ScanCsv(session, path, options)` returns a `Query`, and `WriteCsv(query, path,
options)` writes one. `CsvReadOptions` and `CsvWriteOptions` have the same names
as the Python options. See the comments in `<quixote/csv.h>`.
