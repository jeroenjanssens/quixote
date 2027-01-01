---
type: Explanation
title: "CSV and the command line"
description: "Contracts for reading and writing CSV and for the quixote command-line program."
generated: { by: claude-code/claude-opus-5-6, at: "2026-12-29T14:00:00Z" }
---

# CSV and the command line

Status: proposed 2026-12-29, for the goal in
[CSV and the command line](https://github.com/jeroenjanssens/quixote/blob/dd376913/docs/development-goal.md#csv-and-the-command-line).
Revised after four adversarial review rounds, the fourth of which found no blocking problem, and after roborev's reviews of each commit. This page holds the
contracts. The code may change freely behind them.

## What already exists

The SQL engine needs little for csv-cli-bench. Its 30 queries over data, run
through `Session::Sql` on tables registered from Arrow, give DuckDB's answers
for all but `SELECT * RENAME`. What is missing is reading CSV, writing CSV and
a program. Quixote has no CSV code. A quoted path in `FROM` is read as Parquet,
and `COPY` writes only Parquet and Vortex.

The design uses three engine seams. Where it needs more from one, it says so:

- A **`ScanPlan`** (`src/scan.h`) gives a query parallel contexts that each
  claim part of the input and return batches with source ordinals. The series
  scan (`src/series.cc`) is the smallest one, and the Parquet scan the largest.
- A **`QuerySink`** (`src/sink.h`) prepares batches on several contexts and
  writes them on one ordered I/O context. The Parquet writer uses it.
- **`FileFormatSqlHooks`** (`src/sql/catalog.h`) give a format
  `read_<format>(...)`, registered file tables and `COPY ... (FORMAT <format>)`.
  They carry no options for a format other than Parquet today, so this design
  extends them (see [SQL](#sql)).

## Prior work

- **RFC 4180** defines quoting. Python's `csv` module defines what lenient
  readers do outside RFC 4180, such as a quote inside an unquoted field.
- **HyPer's Instant Loading** (Mühlbauer et al., PVLDB 6(14), 2013) splits the
  input into chunks that threads parse at once, finds delimiters with SIMD, and
  deserializes only what is needed.
- **ParPaRaw** (Stehle and Jacobsen, PVLDB 13(5), 2020) runs the parser's state
  machine over each chunk from every possible start state and composes the
  results in order. That is exact for any position of a chunk boundary.
- **Speculative parsing** (Ge et al., SIGMOD 2019) guesses each chunk's start
  state from the pattern of quotes in a short window, and verifies the guess
  once the previous chunk is parsed. **DuckDB's parallel reader** is in the
  same family: each thread finds a likely row start, and the boundaries are
  verified afterwards. It is the approach to beat.
- **simdjson** (Langdale and Lemire, VLDB Journal 2019) finds quoted regions
  with SIMD comparisons and a carry-less multiplication of the quote bits.
  Langdale's `simdcsv` applies it to CSV.
- **Arrow C++** splits at line breaks. With `newlines_in_values` it is right
  about quoted line breaks but finds chunk boundaries serially, and without it
  it is wrong. **Polars** also splits at line breaks, with heuristics.
- **DuckDB's sniffer** finds the dialect and types from samples, and its
  answers are the oracle of csv-cli-bench and of `tests/sql` in CI.
- For gzip, **zlib-ng** (zlib license) inflates fast in a stream.
  **libdeflate** is as fast but takes whole buffers only. **rapidgzip**
  decompresses one stream in parallel.

## Reading

### The state machine

The tokenizer is one state machine for every dialect it supports. Its states
are: at the start of a row, at the start of a field, in an unquoted field, in a
quoted field, after a quote in a quoted field, after an escape in a quoted
field, after `\r`, and in a comment line. A `"` starts a quoted field only at
the start of a field. Elsewhere in an unquoted field it is a character, as in
Python's `csv`. The escape (`""` by default, or a backslash when given)
applies only in a quoted field. `\n`, `\r\n` and a lone `\r` end a row outside
quotes.

Spaces and tabs between a delimiter and an opening quote, and between a
closing quote and a delimiter or the end of a row, are dropped, so
`1, "x,y"` has two fields, as DuckDB reads it.

**Other text after a closing quote** (`"a"b`) is an error by default, naming
the line. With `strict_mode=false` the text is appended, as Python does. This
is the safety net for a wrong escape: with the default `""`, a field `"x\"y"`
written with backslash escapes fails instead of reading `x\y"`.

A comment line ends at any line terminator, a lone `\r` included.

### Chunks and their start states

A chunk boundary is only placed right after a line-terminator byte: after
`\n`, or after a `\r` that is not followed by `\n`. After such a byte the
machine can be in exactly two states, whatever the dialect:

- **at the start of a row**, if the byte ended a row, ended a comment line, or
  followed a closing quote; or
- **in a quoted field**, if the byte was inside quotes, also after an escape.

No other state can follow a line-terminator byte, so two runs per chunk cover
every case exactly. This is ParPaRaw's method, with boundaries chosen so that
two states are all there are. A chunk is extended past its nominal end to the
next line-terminator byte. A chunk that has none merges with the next one.
The search for that byte stops `max_line_size` bytes past the nominal end. No
row and no comment line may be longer, so a stretch without a terminator fails
in the line that holds it, before the cut, and nothing past the cut is used.
That bounds what each context reads, however long the stretch is. A chunk that
one line covers whole is empty, and is recorded as such without a search: only
the chunk in which that line starts reads to its end.

Reading happens in two passes over each chunk:

1. **Pass 1, from both states.** A context claims a chunk and runs the
   machine from both start states. Each run records its end state, its
   number of rows and of lines (counted as the machine ends them: `\r\n` once,
   a lone `\r` once), the offsets of its first and last row end, the line on
   which its open row started, the number of fields of the row it starts in
   the middle of and of the row it ends in the middle of, and its first
   structural error with that error's row. Resolution adds the fields of a row
   split across chunks, so a row with too many fields is found also when it
   crosses a boundary and there is no pass 2. A run stops at its first error,
   because a chunk is never read past an error. Pass 1 keeps no index of rows.
2. **Resolution.** Chunks are resolved in file order. The first starts at a row
   start, and each next one starts in the state its predecessor's chosen run
   ended in. Resolving adds up row and line counts, so the first row number and
   the first line number of every resolved chunk are known. The context that
   resolves a chunk resolves every following chunk whose pass 1 is done, using
   atomics only, and wakes the query.
3. **Pass 2, from the known state.** A context converts a resolved chunk's rows
   into columns. A row that starts in a chunk belongs to that chunk. If it
   continues into later chunks, the converter waits until resolution has
   counted the row as ended, which proves it whole and without a fault, and
   then reads its bytes again from the input with `StartIO`, up to
   `max_line_size`. If the bytes read again do not end one row, the file
   changed. When a query needs no column, as `count(*)`, there is no pass 2:
   pass 1 of the chosen run already has the rows and the first structural
   error. With `null_padding=false` a count still runs pass 2, to find short
   rows.

**Resolution without locks.** One context at a time resolves, and none waits
for that. When a context finishes pass 1 of a chunk, it stores that with
sequentially consistent ordering and then tries to take an atomic resolver
flag with an exchange. The context that gets it resolves chunks in order while
the next one has finished pass 1, writing each chunk's start state, first row
and first line, and publishing them with a release store of the front. It
then clears the flag with sequentially consistent ordering and checks once more,
also sequentially consistent, whether the next chunk has finished pass 1, taking
the flag again if so. A weaker clear would let Arm move the check before it. A context that does not get the flag goes
on with other work. Storing before checking, on both sides, means a chunk that
finishes while another context resolves is seen by one of them, so no chunk is
left unresolved and no wake-up is lost. Readers acquire the front before they
read a chunk's start. The query is woken after each advance.

**Bounded work in progress.** The chunks that are claimed and not released
are at most twice the number of contexts. A context prefers pass 2 of the
oldest resolved chunk to pass 1 of a new one. The one exception to this bound
and to the limits below, which keeps them from stopping progress, follows
those limits. Releasing a chunk that frees a place under the bound wakes the
query.

**When the consumer may stop early.** With `end_row`, the scan first admits
one chunk, so `LIMIT 10` reads one chunk, not one per context. Once that chunk
is resolved and `end_row` is not reached, it admits as many chunks as the
remaining rows need, estimated from the rows per chunk resolved so far, within
the usual bound, so `LIMIT 5000000` reads in parallel.

For a caller that streams and may stop at any time (`CallerMayStop` without
`end_row`), the scan keeps its own admission limit. It starts at one chunk and
doubles each time the scan delivers the last batch of a chunk, up to the usual
bound. The pipeline calls `Next` for more rows only while its output has room,
so a caller that stops taking rows stops the growth, and one that keeps taking
them reaches full parallelism. `MayBeginPart` and `WantedContexts` do not help
here: they hold back only queries with extra contexts for reads by the
application, which a local file has not. Every raise of the limit wakes the
query.

The limits above give way only where progress needs it: the next chunk to be
resolved is admitted beyond them when no resolved chunk is still unreleased,
or when a converter needs it to finish a row that continues into it. A row
longer than a chunk therefore completes, and a caller that wanted only the
first rows still gets one chunk read, not one per context.

**Which chunk a context converts.** A context takes the chunk for pass 2
atomically: the oldest resolved chunk that no context has taken. `NextOrdinal`
reports the next row of the chunk it holds, `no_more_rows` when every chunk is
taken and no error is pending, and nothing otherwise. A context that holds no
chunk may take any one, or none, so naming the next chunk's first row would be
a guess. The pipeline rests a context whose next row lies past its window, and
a guess that another context then made wrong rested one for good.

**Waiting.** `Next` does a bounded piece of work: pass 1 of a chunk, or a batch
of pass 2. When it has done pass 1 and has no resolved rows to deliver, it
returns `Yield`. `HasToRest` is true exactly when `Next` would return `Waiting`
without starting a read: the context has no rows of its own chunk that it can
convert now, there is no resolved chunk that it can take for pass 2 and no
chunk that it may claim for pass 1, and some chunk is still unresolved. A
converter whose only row left continues into a chunk that another context is
still reading or tokenizing rests, until the resolved front passes that chunk.
If no context has claimed that chunk, the converter claims it and does not
rest. A context with complete rows left in its own chunk never rests. The
pipeline then does not call `Next` and does not count the context as active,
so contexts never wake each other in a loop. `HasToRest` is false once every
chunk is resolved and taken, so `Next` can return `Finished`. Each change that
makes it false wakes the query: an advance of the resolved front, the release
of a chunk under the bound, a raise of the admission limit, and the claim of
the last chunk. A context returns nothing from `NextOrdinal` until it has a
resolved chunk to take. An ordered slot is taken only for a `Ready`
batch, so a context that yields holds none. The scan's `KeepsOrderWithin`
returns false, because a chunk of short rows holds more rows than the
pipeline's default order window.

### SIMD

The machine is written once and has two fast routes, which look at 64 bytes at
a time (`src/csv/block.h`: SSE2 on x86-64, NEON on AArch64, plain C++
elsewhere). Outside quotes and comments, a block gives the positions of delimiters
and line feeds, and unquoted fields and rows are taken from those until the
first byte that needs more thought: a quote, a lone `\r` or the start of a
comment. The machine takes that byte itself, and blocks go on once it is
outside quotes and comments again. Inside a quoted field or a comment, it skips to the next byte that can
end it. A run that only counts looks at the line ends and counts the delimiters
between them.

`Run<false>` leaves both routes out and is the reference. A test compares the
two on random texts, with every start state, dialect option and row limit.

There is no quote mask by carry-less multiplication, as the plan had. The files
measured so far do not need one; a file with every field quoted has not been
measured.

### Errors

Every error has a row number and a line number. A structural error (an
unterminated quote, text after a closing quote, too many fields, a line longer
than `max_line_size`) and a conversion error (a value that does not fit its
type, invalid UTF-8) are stored with their row number, and the first error
**in file order** wins:

- An error is raised only when every row before it has been read without
  error. A context that holds an error claims no chunk after it.
- When the consumer reads the scan in file order up to a known row, the scan
  gets that row as `ScanProjection::end_row`, as for `LIMIT 10` directly over
  the file. Rows from there on are never read, so their errors never count:
  `SELECT * FROM 'f.csv' LIMIT 10` succeeds exactly when its first ten rows are
  good.
- When the consumer reads every row, as an aggregate does, the scan's error is
  the first in file order, whatever the timing. Another operator of the query
  can still fail first.
- When the consumer stops early for another reason, such as a `LIMIT` after a
  filter or a join, a top-K bound, or a runtime filter, how far the scan has
  read when it stops depends on timing. The query then either succeeds, or
  fails with the first error in file order among the rows read. It never
  gives a wrong answer. Making this exact needs the pipeline to raise an error
  in place, when its ordered output reaches the error's row, and is left for
  later. No test in `tests/sql` may depend on such timing, because `--stress`
  would make it flaky.

Structural errors are checked for every row, also by `count(*)`. Conversion
errors are checked only in the columns that the query converts, and only in
rows that reach conversion. A filter can skip a bad value in a column it does
not need, as in DuckDB.

`max_line_size` (64 MiB by default) bounds a row. A stray opening quote that
would swallow the rest of a file fails at that size, naming the line where the
quote opened, before memory runs out.

### Input that can be read twice, and input that cannot

A regular uncompressed file is read with the runtime's I/O at any offset.
Whether `mmap` or `pread` is faster for page-cached files is measured.

Standard input, a FIFO, a process substitution, and a gzip file can be read
only in order, from the start. Such input is sampled only at its start. Of
input that can be read only once, the reader keeps what the sniffer reads and
reads it again first, then the rest. The plan owns the one-shot source, and
opening the plan a second time, as a self-join of `/dev/stdin` would, is an
error rather than an empty result. A regular gzip file is opened again for
each pass instead, and checked as a file read at any offset is, so a query may
read it twice.

Reading in order needs no dedicated context, which the pipeline could hold
back. Chunks are read one at a time: a context claims the next chunk only once
the one before it is read, and reads it with `StartIO`, without holding a CPU
worker. The read takes the bytes after the end of the chunk before, then more,
until it passes the nominal size, and ends where a chunk of a file does. Its
buffer comes from the query's budget and grows as the input lasts, so a short
input takes only what it needs. A row that starts in one chunk and ends in a
later one is put together from those chunks, which stay in memory until every
chunk before them is converted; so the bound on work in progress counts chunks
from that frontier rather than from the last one given back. When the consumer
stops, the stage tells the scan, as it does for files the application reads: no
more chunks are claimed, and a read that waits for the writer ends. On macOS
that wait uses `select`, because `poll` never reports that the writer of a
named pipe closed it.

This departs from the plan in three ways, each left for measurement on a
dedicated host. Inflating runs on the I/O thread that reads, not under an
atomic token on a CPU context. A pipe is read with `StartIO`, not
`StartHostCall`, so a writer that never writes holds an I/O thread until the
query stops. And a read waits until its chunk is full or the input ends, so the
rows of a slow writer wait for 8 MiB of them. Chunks of a file are 512 KiB, but
smaller ones here made gzip input slower: each has to be handed from the thread
that reads to one that parses.

`/dev/stdin` is CSV and is read once as a stream, also when standard input is
redirected from a regular file: opening it again would give the descriptor, not
the file, and on macOS one that shares its offset. Its content is not looked
at to choose the format, because that would take bytes from the scan. So are
`/dev/fd/N` and `/proc/self/fd/N`. `-` is the command-line program's.

A regular file is opened for each read and closed after it, so that a scan of
many files, as a glob gives, keeps open only those that it reads. Each read
checks that the file's size, modification time and inode are those seen when
the query was planned, before and after it reads, and the path is checked again
after each chunk, so a file renamed over the path counts as a change too. A
file that grows during a query is an error. Opening costs a system call for
each chunk of 512 KiB. A chunk of that size stays in a core's cache from the
first pass to the second. With 8 MiB, many threads waited for memory. A file of
more than 16 GiB has larger chunks, so that there are at most 32,767.

### Gzip

A file that starts with `1f 8b` is gzip, whatever its name, and so is a
stream that does. It is inflated in order as it is read, as above. Members are
read one after another, each member's CRC and length are checked, and zero
bytes after the last member are ignored. Other bytes there are an error, and
so is input that ends inside a member. Gzip inside gzip is inflated once and
then refused by name. A glob or a missing file whose name ends in `.csv.gz`,
`.tsv.gz` or `.txt.gz` is CSV.

The inflater is zlib-ng 2.3.3, vendored in `third_party/zlib-ng` and built by
`cmake/ZlibNg.cmake` with its functions chosen when compiling: NEON and CRC32
on Apple Silicon, the generic ones elsewhere until those are measured. Every
external symbol is renamed with a `quixote_` prefix and hidden, so an
application can link its own zlib. libdeflate does not stream, and the Parquet
reader's DEFLATE decoder does not stream either.

### Dialect

The sniffer reads the first 1 MiB, or 20,480 rows if those come first:

- **Delimiter**: of `,`, `;`, tab and `|`, only those that split rows compete:
  those whose most common number of fields in the sample, counted with quotes
  respected and blank lines left out, is 2 or more. The one with the most rows
  of that number wins, and
  then the one with the higher number. On a tie, and when none splits rows,
  `,`. So a stray `;` in a note or a text does not win over `,`.
- **Quote** `"`. **Escape**: the sample is parsed with `""` and with a
  backslash. A backslash is chosen only when the sample parses without error
  with it and fails with `""`; otherwise `""`.
- The sniffer accepts invalid UTF-8 in rows, which only makes a column text.
  The error comes from conversion, if a query converts that value. A header
  name that is not valid UTF-8 is an error of the sniffer, unless
  `encoding='latin-1'` is given.
- The scan never reads the header, so the sniffer reports its faults: a header
  longer than `max_line_size`, and in strict mode text after a closing quote.
- **Header**: given, or sniffed. The first row is a header if every column is
  text, or if some column of the first row does not fit the type that the rows
  below give that column. A file with one row is a header without rows. So a
  one-column list of words without a header loses its first word to the header
  unless `header=false` is given.
- A leading UTF-8 **BOM** is removed. A UTF-16 BOM is an error that says the
  file is UTF-16, and so is a sample of which more than a quarter of the bytes
  are NUL, as UTF-16 text without a BOM has. An Excel `sep=;` first line sets
  the delimiter and is skipped.

An option always wins over the sniffer.

### Types

Each column gets the first of these types that all its sampled values fit,
NULLs aside. Values never change: a value that a type cannot hold exactly makes
the column a wider type or text.

| Type | Values |
|---|---|
| `BOOLEAN` | `true` or `false`, in any case |
| `BIGINT` | an optional sign and digits that fit 64 bits, without a leading zero |
| `DECIMAL(38,0)` | such integers that do not fit 64 bits, up to 38 digits |
| `DOUBLE` | a decimal number with an optional exponent that parses to a finite double, and to a nonzero one when the text is not zero; `inf`, `-inf` and `nan` in any case |
| `DATE` | `YYYY-MM-DD`, a valid date from year 1 to 9999 |
| `TIME` | `HH:MM`, with optional `:SS` and a fraction of up to 6 digits |
| `TIMESTAMP` | a date, or a date, `T` or a space, and a time as above |
| `TIMESTAMP_NS` | the same, when some fraction has 7 to 9 digits, from 1677-09-22 to 2262-04-11 |
| `TIMESTAMPTZ` | a timestamp with `Z`, `±HH`, `±HHMM` or `±HH:MM` in every non-NULL value |
| `VARCHAR` | anything else, and a column with no value in the sample |

"Values never change" means this, and the gate in the goal is read the same
way: an integer keeps every digit, and a decimal number is the double nearest
to it, as every CSV reader that produces doubles makes it. So an integer
without a fraction or exponent is `DOUBLE` only while it is exact there: an
integer beyond 2^53 next to a fraction makes the column `VARCHAR`. A date alone
in a `TIMESTAMP` column is midnight. Zoned and unzoned timestamps together are
`VARCHAR`. A number with a leading zero, such as `01234`, is text, as DuckDB
reads it, but `0`, `0.5` and `-0.5` are numbers. A fraction of more than 9
digits, or a time outside the range of its type, makes the column `VARCHAR`.
Quoted values have the same types and the same NULL tokens as unquoted ones.
Spaces around a value are ignored by a typed column and kept in text.

**The sample** is the sniffer's sample at the start, plus, for a regular
uncompressed file, up to 32 windows of 64 KiB spread across it. A window's
start is found speculatively: the reader skips to the next line-terminator
byte and parses ahead from both start states. A window is used only if exactly
one of the two gives every row the header's number of fields. Windows only
**hint** types: they never decide where rows are, and a window that fails the
check is ignored. Sampling is a bound on planning cost, not a proof. A later
value that does not fit is an error that names the file, line, column and
value, and the options that fix it.

### NULLs

- An empty field is NULL. A quoted empty field (`""`) is NULL too, as in
  DuckDB, Arrow and pandas. `allow_quoted_nulls=false` makes it an empty text,
  which, like any text, a typed column does not fit: the column becomes
  `VARCHAR`, as in DuckDB.
- In a typed column, a value of only spaces, and the exact texts `NA`, `N/A`,
  `NULL`, `null` and `None`, are NULL. They decide no type: a column whose
  values are `1`, `NA` and `3` is `BIGINT` with a NULL. In a text column they
  are text. A column of nothing but such tokens is text.
- `nan` is a `DOUBLE` NaN, never a NULL.
- An explicit `nullstr='NA'` or `nullstr=['NA', '-']` replaces the token list
  and applies to every column, text columns included, as in DuckDB. Only the
  default list is limited to typed columns. `nullstr=''` keeps only the empty
  field.
- `types={'col': 'BIGINT'}` keeps the token list for that column.
  `types={'col': 'VARCHAR'}` makes the tokens text, as in any text column.

### Text

Text must be valid UTF-8, checked per field after pass 2 has its bytes, so a
character split by a chunk boundary is whole by then. Invalid UTF-8 is an error
with the line number. `encoding='latin-1'` transcodes each field after it is
tokenized. NUL bytes are kept.

### Rows and header names

- A row with fewer fields than the header is padded with NULLs.
- A row with more fields is an error. With `strict_mode=false` the extra
  fields are dropped.
- In a file of several columns, a blank line is skipped. In a file of one
  column, a blank line is a row with a NULL, so a NULL written by the writer
  reads back. Blank lines at the end of a one-column file are NULL rows too,
  as in DuckDB.
- A quote that is still open at the end of the input is an error naming the
  line where it opened.
- An empty header name becomes `column<n>`, with `n` its position from 0, and
  without a header every column is named so. A name that comes again gets `_1`,
  `_2` and so on. Both are as in DuckDB. Names compare without regard to ASCII
  case, as SQL compares them, so `a` and `A` repeat each other, and the names
  in `types` match the same way.
- A header without rows gives no rows, and its columns are `VARCHAR`. An empty
  file is an error.
- `comment='#'` skips lines that start with `#`. Comments are off by default.
- Line numbers count every line of the file, blank lines, comments and quoted
  line breaks included, from 1.

### The scan

The CSV scan is a `ScanPlan`. A batch's ordinal is its first row's number, so
a query that keeps file order, such as `LIMIT 10` without `ORDER BY`, gets the
first rows of the file. A context converts only the columns that the query
uses. A filtered scan converts the filter's columns first, evaluates the
predicates itself, and converts the other columns only for the rows that pass;
the others stay NULL and are never parsed. A value that does not fit in a row
that passes ends the batch before that row, so no row with a wrong value goes
out, and the error follows the rows before it in file order. Where the
pipeline leaves the predicates to itself, as with runtime filters, the scan
converts every column of every row. With `end_row`, the scan claims no chunk that starts at or
after it and converts no row from there, and `NextOrdinal` reports the next
row so the pipeline rests a context that is past it.

Every buffer of the scan is charged to the query's budget. A chunk's bytes are
released once pass 2 has converted its rows. A row that goes on past its chunk
is read again from the input, so no chunk holds bytes for another.

A batch has as many rows as an index of 256 KiB has room for, with 16 bytes for
each field that the query uses. Values take a short route when they are what
most values are: at most 15 digits with or without a point, or text in a batch
that is all ASCII. Everything else goes to the parsers under [Types](#types),
and a test checks that the short routes agree with them.

The sniffer's sample is read when the query is planned, outside of any query,
so it may be at most the session's query memory; a larger whole-file sample
is a resource error that suggests a number of rows. The sniffer keeps the text
of the first row and, for each column, the flags of the types that its values
fit, not the values themselves.

## Writing

The CSV writer is a `QuerySink`. Its preparation contexts format slices of
batches in parallel, and the ordered I/O context writes them in the query's
order as they come. At most eight contexts prepare: they keep the one that
writes busy, and with more, waking those that wait took more time than they
saved. A context takes the next slice under the writer's lock, which
numbers it, and formats it outside of the lock. No context does per-row work
while it holds a lock.

A slice has at most about 256 KiB of text, or a sixteenth of the query's memory
if that is less, so that a large batch never needs all of its text at once. Its
rows are found from the most bytes they can take: a fixed width for each value
of a number, date or boolean, and twice the bytes of a text (four times those of
a BLOB), which the offsets of the batch give for any range of rows. A binary
search over those finds the end of a slice without a look at each row, and a
long value makes only its own slice small. The text that is formatted and not
yet written, and the bounds of the slices being formatted, stay within a quarter
of the query's memory; one slice, of at least one row, is always taken when
nothing waits to be written, so a write goes on with any memory that holds one.

- The header is written first, also when the result has no rows.
- Text is quoted when it holds the delimiter, a quote, `\r` or `\n`, or starts
  or ends with a space. A quote in quoted text is doubled.
- With a delimiter that a number, a date or a boolean can hold, such as a space,
  `.`, `-`, `:` or a letter, such a value is quoted where it holds it. With `,`,
  `;`, `|` or a tab no value but text is ever looked at.
- NULL is an empty field. An empty text is `""`. In a one-column result a NULL
  is an empty line.
- `DOUBLE` and `REAL` use the shortest digits that read back as the same value,
  with `.0` on an integral value (`7.0`), as Quixote casts them to text. A value
  with at most six decimals is written by a shorter route that gives the same. NaN and
  the infinities are `nan`, `inf` and `-inf`.
- Integers, decimals, booleans, dates, times, timestamps and BLOBs are written
  as Quixote casts them to text.
- A struct, list or map column is an error that names the column.

What reads back unchanged: with the types given to the reader (`types={...}`)
and `allow_quoted_nulls=false`, every column of a type that the reader reads.
`DECIMAL` and `REAL` read back as `DOUBLE`, with the same digits. Without the
types, a text that looks like a number, date or boolean, or like a NULL token,
is read with that type, and an empty text reads back as NULL.

A file is written to a temporary name and renamed when the query succeeds, as
Parquet files are. Standard output, a device or a FIFO is written directly and
in order, with no temporary file and no buffering of the whole result, and gets
what was written before an error. A descriptor of the process, such as
`/dev/stdout` or `/dev/fd/3`, is duplicated rather than opened again: on Linux,
opening it again would start a regular file behind it at offset 0 and drop
`O_APPEND`. The code that writes files moved from the Parquet library into the
core for this. Parquet still replaces a FIFO with a file.

## SQL

- `read_csv(path, delim, header, quote, escape, nullstr, allow_quoted_nulls,
  types, all_varchar, strict_mode, null_padding, comment, encoding,
  sample_size, max_line_size)`. The names are DuckDB's, so the same statement
  runs in both. The defaults differ where this page says so: `null_padding` is
  on, and `nullstr` has the token list. `strict_mode=false` appends text after
  a closing quote (`"x"y` reads `xy`, as Python reads it), where DuckDB keeps
  only `x`. `sep` is another name for `delim`, and `'\t'` is a tab, as in
  DuckDB. `types` is a struct of type names, as in `{'price': 'DOUBLE'}`.
- `FileScanOptions` holds the named arguments as they are written: a name and
  a boolean, a number, a text, a list of texts or a struct of texts. They are
  comparable, because the options are part of the key under which a statement
  reuses a scan. The planner checks the names; the CSV component checks the
  values, with the same code for Python's `scan_csv`, so both say the same.
  Registering a CSV file as a catalog table is left for later; until then
  `CREATE VIEW ... AS SELECT * FROM read_csv(...)` sniffs at each statement.
- `COPY ... TO 'file.csv' (FORMAT CSV, HEADER true, DELIMITER ',')`. `DELIM`
  and `SEP` are other names of `DELIMITER`, and `'\t'` is a tab. Unlike DuckDB,
  the delimiter is one character, and `COMPRESSION` is refused.
- A quoted path in `FROM` chooses its format by its content first: `PAR1` at
  the start is Parquet, and `1f 8b` at the start is gzip (read as CSV).
  Otherwise `.csv`, `.tsv` and `.txt` are CSV (the sniffer finds the tab of a
  `.tsv`), and any other regular file is Parquet, as before. A file that is
  not regular, such as `/dev/stdin` or a FIFO, is CSV, because Parquet cannot
  be read without seeking. A directory is Parquet, as before, and a glob
  follows the extension of its pattern. Looking at the content is I/O, so it
  happens where the planner opens files, not in the parser. A Vortex file
  needs `read_vortex`, as before.
- `COPY ... TO` without `FORMAT` chooses by the extension as reading does:
  `.csv` and `.txt` write CSV, and `.tsv` writes CSV with a tab. This changes
  what such a statement did before, which wrote Parquet.

## C++ and Python

- `include/quixote/csv.h` declares `ScanCsv(session, path or paths,
  CsvReadOptions)`, `WriteCsv(query, path or OutputFile, CsvWriteOptions,
  ExecutionOptions)` and `EnableCsvSql(session)`. The library is `quixote_csv`,
  built by default and installed with the SDK. It depends on the core, and on
  zlib-ng only if measurement chooses it.
- Several files are read one after another, as a balanced tree of unions.
  Their column names must agree. Each file is sniffed, and the sniffer's state
  of each column, what all of its values fit, is merged over the files, so a
  column gets the type it would get if the files were one: a file without a
  value in the column counts for nothing, and an integer that a double does not
  hold beside a fraction makes VARCHAR, as within one file. A type given by an
  option wins in every file. A file whose sniffed types differ from the common
  ones is sniffed again with those given. `sample_size=-1` samples the whole
  file, if it fits the session's query memory.
- `delim` and `sep` are one option, and giving both is an error. A line break
  cannot be the delimiter, quote, escape or comment, and the delimiter cannot be
  the quote.
- Python: `qe.scan_csv(path, **options)` and `Query.sink_csv(path,
  **options)`, with the same options as SQL.
- ADBC: through SQL.

## The command-line program

`quixote` takes SQL and nothing else:

```sh
quixote -c "SELECT count(*) AS n FROM 'data.csv'"
quixote script.sql
echo "SELECT 1" | quixote
```

- It runs the statements in order. Each statement that returns rows writes
  them to stdout as CSV with a header. With several such statements, their
  tables follow one another. A statement that fails stops the program; rows
  that it wrote before it failed stay written. Other formats are written with
  `COPY`.
- `--threads`, `--memory-limit` and `--spill-dir`, and the variables
  `QUIXOTE_THREADS`, `QUIXOTE_MEMORY_LIMIT` and `QUIXOTE_SPILL_DIR`, set the
  runtime. By default it uses the host's CPUs, with their affinity and cgroup
  limits, the host's memory limit, and a spill directory under `$TMPDIR` that
  is made at the first spill and removed at exit. Queries run one at a time, so
  each may grow from a quarter to half of the memory limit before it goes to
  disk, as with the default limits of the library. There, a query that reads a
  pipe or a compressed file, or writes to an `OutputFile`, does not grow, because
  another query could wait for it. In the program none can.
- An error goes to stderr with exit status 1. A wrong argument exits with 2.
  The program ignores `SIGPIPE`. When stdout is closed (`EPIPE`), the query is
  cancelled and the program exits with status 0 and no message. Any other
  write error, such as a full disk, exits with 1. After `EPIPE` the remaining
  statements are skipped. `SIGINT` cancels the query, waits for its work to
  end, removes the spill directory, and exits with 130. Work that has not ended
  a second later, such as a read of a stdin where no data comes, is left to the
  exit.
- On Linux a pipe on stdout is made 1 MiB, the most that any user gets, so that
  a write waits for the reader less often.
- `--version` prints the version, and `--help` the options.
- On Windows the program takes its arguments as UTF-16 (`wmain`) and converts
  them to UTF-8, sets stdout to binary so that rows end in `\n`, sets the
  console to UTF-8, and cancels on Ctrl-C from a thread that a console handler
  starts.

It is one native executable. On Linux it links libstdc++ statically, and glibc
and libgcc dynamically, built against the oldest glibc of the wheels, so that it
runs where the wheels run and keeps glibc's licence obligations as they are
for any program. libgcc has to be the shared one: glibc runs the function of
`std::call_once` and unwinds with it, so with a copy of its own an error thrown
there would end the program. On macOS it uses the system's libc++. The wheel puts the
executable in its scripts, so it starts without Python.

### Startup

The budget is 2.5 ms above `/usr/bin/true` on this machine, and the program takes
2.1 ms more. It was 1.0 ms at first, which the program misses. Times are medians of 1,600 runs of `hyperfine -N` on 2026-12-31 on
an i9-14900K with 32 threads, a warm file cache and a build without Parquet:

| Command | Before | After |
|---|---|---|
| `/usr/bin/true` | 0.83 ms | 0.83 ms |
| `quixote --version` | 1.35 ms | 1.36 ms |
| `quixote -c "SELECT 1"` | 5.07 ms | 2.89 ms |

Loading the program is 0.5 ms of what is left. The rest is spread over finding
the limits of the host, starting threads, planning, and the steps of the query,
which go from one thread to another.

What was measured to cost, and does not any more:

- The pools of the program start with one thread. The next three start one by
  one, when as many tasks are there at the same time, and all others when five
  are (`MakeGrowingThreadPool`). Before, 41 threads started for each query. The
  runtimes of the library keep the pool that starts all threads at once, and that
  reports it when the system does not give them.
- A query that is certain to have few rows has one context that formats, and the
  rows are made before the others begin. Else a query of one row had work for ten
  contexts and woke that many threads.
- Linux takes 0.24 ms to list the mounts of a process. If the control groups are
  only of the second version and at their usual place, they are not listed. Files
  of the kernel are read without a stream.
- For the main thread, glibc reads the list of all mappings to find its stack.
  The program finds it from what the kernel put at its top, unless the stack may
  grow beyond 64 MiB.
- The spill directory is made and checked at the first spill
  (`RuntimeAccess::MakeForProgram`), not at the start. A query that does not
  spill also runs where it cannot be made; one that spills fails with the
  reason. A directory given with `--spill-dir` is checked at the start.
- The program exits with `_exit` once its output is flushed and its spill
  directory removed, without destroying the runtime, whose threads would only
  be joined.

## What is left out

- Writing compressed CSV, reading other compressions, reading URLs.
- Parallel gzip inflation.
- Widening a type during a query.
- The windows of the type sample: only the start of a file is sampled so far.
- Delimiters or quotes of more than one byte.
- Other output formats of the program than CSV, and an interactive shell.

## Tests and oracles

| What | Oracle |
|---|---|
| Quoting, line endings, delimiters, embedded line breaks, escaped quotes, short rows | Python's `csv` module, and DuckDB with `all_varchar`, explicit `delim`, `quote`, `escape`, `null_padding`, `allow_quoted_nulls=false`, `parallel=false` and `comment=''` |
| Text after a closing quote, quotes inside fields (`strict_mode=false`) | Python's `csv` module with its defaults |
| Types and NULL tokens | The table above. DuckDB where it agrees; `skipif duckdb` with the reason where it does not |
| Errors and their line numbers | The policy above |
| Benchmark queries | DuckDB through csv-cli-bench |

Generated tests (`tests/python/test_csv_oracle.py`) write random files with
the quirks of the first two rows of this table and compare the fields as text,
and a count. Quixote and DuckDB are compared with NULL apart from `''`; Python,
which has no NULL, with NULL as `''`. Spaces alone after a closing quote are
left out of the lenient files, because they do not count here and Python keeps
them. Pull requests run 8 seeds; `QUIXOTE_CSV_ORACLE_SEEDS=400` runs more. The
nightly workflow does not run them yet. Native tests read every fixture with
chunks of 64 bytes, starting the chunk search at every byte offset, including
the Latin-1 and NUL-byte fixtures, and compare with a read in one chunk.
