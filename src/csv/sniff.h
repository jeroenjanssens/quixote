// SPDX-License-Identifier: MIT
#pragma once

// The sniffer of docs/design/csv.md: from the start of the input and the options given, the dialect, whether the first
// row is a header, and the names and types of the columns.

#include "csv/tokenizer.h"
#include "csv/values.h"
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace quixote::detail::csv {

// What the reader is told. Anything not given is sniffed. The names are DuckDB's.
struct CsvOptions {
  std::optional<char> delimiter, quote, escape, comment;
  std::optional<bool> header;
  // Replaces the default NULL tokens and applies to every column.
  std::optional<std::vector<std::string>> nullstr;
  bool allow_quoted_nulls = true;
  // Types of columns by name.
  std::vector<std::pair<std::string, CsvType>> types;
  bool all_varchar = false;
  bool strict_mode = true;
  bool null_padding = true;
  bool latin1 = false;
  // The sniffer reads this much of the start of the input, or this many rows if those come first. kWholeFile, for both,
  // samples the whole input.
  static constexpr uint64_t kWholeFile = std::numeric_limits<uint64_t>::max() - 1;
  uint64_t sample_bytes = uint64_t{1} << 20;
  uint64_t sample_rows = 20480;
  // The most bytes that the sample may have, which planning holds outside of any query: a session's query memory.
  uint64_t most_sample_bytes = std::numeric_limits<uint64_t>::max();
  uint64_t max_line_size = uint64_t{64} << 20;
  bool operator==(const CsvOptions&) const = default;
};

struct Sniffed {
  Dialect dialect;
  // Where the input's text starts: after a byte order mark and an Excel sep= line.
  uint64_t data_start = 0;
  // Where the rows start, after the header, and the number of the line there, counted from 1.
  uint64_t rows_start = 0;
  uint64_t first_line = 1;
  bool header = false;
  std::vector<std::string> names;
  std::vector<CsvType> types;
  // What the values of each column in the sample were, before options gave types. Several files merge them.
  std::vector<TypeSniffer> values;
};

// `sample` is the start of the input; `whole` says that it is all of it. `source` names the input in errors. Throws
// EngineError(Invalid) for an empty input, UTF-16, a quote in the first row that never closes, a fault in the header,
// a header name that is not valid UTF-8 without encoding='latin-1', and options that do not fit the input.
Sniffed Sniff(std::span<const char> sample, bool whole, const CsvOptions& options, std::string_view source);

// Whether a field is NULL in a column of this type, before conversion. `quoted` says that it was quoted.
bool IsNullField(std::string_view field, bool quoted, CsvType type, const CsvOptions& options);

}  // namespace quixote::detail::csv
