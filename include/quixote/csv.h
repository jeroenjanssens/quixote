// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "quixote/batch.h"
#include "quixote/file.h"
#include "quixote/query.h"

namespace quixote {
// How to read CSV. Each option left out is sniffed from the start of the file. The names are those of DuckDB's
// read_csv, and SQL's read_csv takes the same ones.
struct CsvReadOptions {
  std::optional<char> delim = {};   // ',', ';', '\t' or '|' when sniffed.
  std::optional<char> quote = {};   // '"' when left out.
  std::optional<char> escape = {};  // The quote itself ("" in a field), or a backslash if only that parses.
  std::optional<char> comment = {};  // Lines that start with it are skipped. None when left out.
  std::optional<bool> header = {};  // Whether the first row names the columns.
  // The texts that are NULL in every column. Without them, an empty field is NULL, and in a column that is not
  // text, so are a field of spaces and the usual words for a missing value, such as NULL and NA.
  std::optional<std::vector<std::string>> nullstr = {};
  bool allow_quoted_nulls = true;  // Whether a quoted empty field, "", is NULL too.
  // The type of a column by its name, in place of the sniffed one: BOOLEAN, BIGINT, DECIMAL(38, 0), DOUBLE, DATE,
  // TIME, TIMESTAMP (micro- or nanoseconds), TIMESTAMP WITH TIME ZONE (microseconds, UTC) or VARCHAR.
  std::vector<std::pair<std::string, Type>> types = {};
  bool all_varchar = false;  // Every column as text.
  // Whether text after the closing quote of a field is an error. Without it, "x"y reads xy.
  bool strict_mode = true;
  // Whether a row with fewer fields than the header has NULL in the others. Without it, such a row is an error.
  bool null_padding = true;
  std::string encoding = "utf-8";  // Or "latin-1". Invalid UTF-8 in a value that a query reads is an error.
  // How many rows the sniffer reads, at most 1 MiB of them; -1 reads the whole file.
  int64_t sample_size = 20480;
  uint64_t max_line_size = uint64_t{64} << 20;  // The most bytes of a row.
};
// Sniffs the file now; its rows are read when the query runs. The file must stay as it is while a query made from
// it runs, which the scan checks. A file that starts with the bytes 1f 8b is gzip, whatever its name, and is inflated
// as it is read. A path that can be read only once, such as /dev/stdin or a named pipe, is sampled now and read in
// order when the query runs, so its writer must stay until then, and a query over it runs only once. A path may also
// be a directory, which stands for its .csv files, or a glob pattern with *, ? or [...]; both give their files sorted
// by path.
QUIXOTE_EXPORT Query ScanCsv(const Session& session, const std::string& path, CsvReadOptions options = {});
// The rows of several paths, one after another, in their order. All files must have the same column names. A column
// gets the type it would get if the files were one: integers beside fractions make DOUBLE only while a double holds
// every sampled integer exactly, and VARCHAR otherwise; a file without a value in the column does not count; and a
// type given in `types` wins in every file.
QUIXOTE_EXPORT Query ScanCsv(const Session& session, const std::vector<std::string>& paths,
                             CsvReadOptions options = {});
// How to write CSV. The names are those of DuckDB's COPY ... (FORMAT CSV).
struct CsvWriteOptions {
  char delim = ',';
  bool header = true;     // A first line with the names of the columns, also if there are no rows.
  bool overwrite = false;  // Only for a path.
};
// Writes the rows in the order of the query. Text is quoted when it holds the delimiter, a quote, a line break or a
// space at its start or end, and a quote in it is doubled. NULL is an empty field and an empty text is "". Every
// other value is written as a cast to text writes it. A struct, list or map column is an error.
// A path gets the file only when the query has succeeded, as a Parquet file does. Standard output, a device, a named
// pipe and a path such as /dev/fd/3 are written as the rows come, and get what was written before an error.
QUIXOTE_EXPORT void WriteCsv(const Query& query, const std::string& path, CsvWriteOptions options = {},
                             ExecutionOptions execution = {});
// EXPERIMENTAL: this can still change. Writes to a file of the application, as WriteParquet does.
QUIXOTE_EXPORT void WriteCsv(const Query& query, std::shared_ptr<OutputFile> file, CsvWriteOptions options = {},
                             ExecutionOptions execution = {});
// Enables read_csv(...), CSV files in FROM and COPY ... (FORMAT CSV) on this session.
QUIXOTE_EXPORT void EnableCsvSql(Session& session);
}  // namespace quixote
