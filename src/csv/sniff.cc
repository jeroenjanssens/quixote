// SPDX-License-Identifier: MIT
#include "csv/sniff.h"
#include "csv/text.h"
#include <quixote/error.h>
#include <algorithm>
#include <limits>
#include <map>
#include <set>

namespace quixote::detail::csv {

namespace {

struct Field {
  std::string text;
  bool quoted = false;
};
using Row = std::vector<Field>;

// The fields of the first rows.
struct Rows {
  static constexpr bool kEmits = true;
  std::span<const char> bytes;
  const Dialect* dialect;
  uint64_t most;
  std::vector<Row> rows;
  Row row;
  std::string scratch;
  void Field(uint64_t begin, uint64_t end, uint8_t flags) {
    if (rows.size() < most)
      row.push_back({std::string(Decode(bytes, begin, end, flags, *dialect, scratch)), (flags & kFieldQuoted) != 0});
  }
  void EndRow() {
    if (rows.size() < most) rows.push_back(std::move(row));
    row.clear();
  }
};

// The types of the values of the first rows, without keeping them: the text of the first row, which may be the header,
// and a TypeSniffer for each column over that row and over the rows below it. A sniffer is a set of flags, so a whole
// file sampled costs no more than its first row.
struct Values {
  static constexpr bool kEmits = true;
  std::span<const char> bytes;
  const Dialect* dialect;
  const CsvOptions* options;
  uint64_t most;
  size_t columns;
  Row first;
  std::vector<TypeSniffer> head, below;
  uint64_t rows = 0;
  size_t field = 0;
  std::string scratch;
  void Field(uint64_t begin, uint64_t end, uint8_t flags) {
    if (rows < most && field < columns) {
      const auto text = Decode(bytes, begin, end, flags, *dialect, scratch);
      const bool quoted = (flags & kFieldQuoted) != 0;
      if (!rows) first.push_back({std::string(text), quoted});
      if (!IsNullField(text, quoted, CsvType::kBigint, *options)) (rows ? below : head)[field].Add(TrimSpaces(text));
    }
    ++field;
  }
  void EndRow() {
    if (rows < most) ++rows;
    field = 0;
  }
};

// How many fields each of the first rows has.
struct Counts {
  static constexpr bool kEmits = true;
  uint64_t most;
  std::map<uint64_t, uint64_t> rows_with;
  uint64_t fields = 0, seen = 0;
  void Field(uint64_t, uint64_t, uint8_t) { ++fields; }
  void EndRow() {
    if (seen++ < most) ++rows_with[fields];
    fields = 0;
  }
};

[[noreturn]] void Fail(std::string_view source, std::string_view what) {
  throw EngineError(ErrorCode::Invalid, std::string(source) + " " + std::string(what));
}

// The number of the line that `offset` is on, counted from 1: \n, \r\n and a lone \r each end one.
uint64_t LineAt(std::span<const char> bytes, uint64_t offset) {
  uint64_t line = 1;
  for (uint64_t i = 0; i < offset && i < bytes.size(); ++i)
    line += bytes[i] == '\n' || (bytes[i] == '\r' && (i + 1 >= bytes.size() || bytes[i + 1] != '\n'));
  return line;
}

bool StartsWith(std::span<const char> bytes, std::string_view prefix) {
  return bytes.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), bytes.begin());
}

// Whether the sample reads without a fault with this dialect.
bool ReadsCleanly(std::span<const char> body, bool whole, const Dialect& dialect) {
  CountOnly none;
  return Run(body, 0, body.size(), Start::kRow, dialect, none, false, whole).fault.problem == Problem::kNone;
}

}  // namespace

bool IsNullField(std::string_view field, bool quoted, CsvType type, const CsvOptions& options) {
  if (field.empty()) return !quoted || options.allow_quoted_nulls;
  if (options.nullstr) return std::find(options.nullstr->begin(), options.nullstr->end(), field) != options.nullstr->end();
  if (type == CsvType::kVarchar) return false;
  const std::string_view value = TrimSpaces(field);
  return value.empty() || IsNullToken(value);
}

Sniffed Sniff(std::span<const char> sample, bool whole, const CsvOptions& options, std::string_view source) {
  Sniffed sniffed;
  uint64_t start = 0;
  if (StartsWith(sample, "\xEF\xBB\xBF")) start = 3;
  if (StartsWith(sample, "\xFF\xFE") || StartsWith(sample, "\xFE\xFF"))
    Fail(source, "is UTF-16; convert it to UTF-8 first");
  if (StartsWith(sample, "\x1f\x8b")) Fail(source, "is compressed with gzip, which CSV reading cannot do yet; decompress it first");
  // UTF-16 without a byte order mark has a NUL in every other byte of ASCII text.
  if (!sample.empty() && std::count(sample.begin(), sample.end(), '\0') * 4 > static_cast<std::ptrdiff_t>(sample.size()))
    Fail(source, "is UTF-16 or binary; convert it to UTF-8 first");

  Dialect dialect;
  dialect.quote = options.quote.value_or('"');
  dialect.escape = dialect.quote;
  if (options.comment) {
    dialect.comment = *options.comment;
    dialect.has_comment = true;
  }
  dialect.max_line_size = std::numeric_limits<uint64_t>::max();
  // An Excel sep= first line sets the delimiter.
  std::optional<char> delimiter = options.delimiter;
  {
    const auto rest = sample.subspan(start);
    if (StartsWith(rest, "sep=") && rest.size() >= 6 && (rest[5] == '\n' || rest[5] == '\r')) {
      if (!delimiter) {
        // The options refuse these as a delimiter; so does the file.
        if (rest[4] == '\n' || rest[4] == '\r' || rest[4] == dialect.quote)
          Fail(source, "has a sep= line whose delimiter is a line break or the quote");
        delimiter = rest[4];
      }
      start += 6;
      if (rest[5] == '\r' && rest.size() > 6 && rest[6] == '\n') ++start;
    }
  }
  sniffed.data_start = start;
  // The sample ends at its last line-terminator byte, unless it is all of the input.
  std::span<const char> body = sample.subspan(start);
  if (!whole) {
    size_t cut = body.size();
    while (cut > 0 && body[cut - 1] != '\n' && body[cut - 1] != '\r') --cut;
    if (cut > 0) body = body.first(cut);
  }

  if (!delimiter) {
    // Only delimiters that split rows compete: those whose most common number of fields is 2 or more. The most rows
    // with that number win, then the higher number; a tie, or none that splits, keeps the comma.
    // The quote is never the delimiter.
    delimiter = dialect.quote == ',' ? ';' : ',';
    uint64_t best_rows = 0, best_fields = 0;
    for (char candidate : {',', ';', '\t', '|'}) {
      if (candidate == dialect.quote) continue;
      Dialect trial = dialect;
      trial.delimiter = candidate;
      trial.strict = false;
      Counts counts{options.sample_rows};
      Run(body, 0, body.size(), Start::kRow, trial, counts, false, whole);
      uint64_t common = 0, rows = 0;
      for (auto [fields, with] : counts.rows_with)
        if (with >= rows) common = fields, rows = with;
      if (common < 2) continue;
      if (rows > best_rows || (rows == best_rows && common > best_fields)) {
        delimiter = candidate;
        best_rows = rows;
        best_fields = common;
      }
    }
  }
  dialect.delimiter = *delimiter;
  if (options.escape) {
    dialect.escape = *options.escape;
  } else {
    // A backslash only when the sample reads with it and not with doubled quotes.
    Dialect backslash = dialect;
    backslash.escape = '\\';
    if (ReadsCleanly(body, whole, backslash) && !ReadsCleanly(body, whole, dialect)) dialect.escape = '\\';
  }

  // The first rows, read leniently: a fault in a row is the scan's to report, with its line, and one in the header is
  // reported below. The first row gives the number of columns.
  Dialect reading = dialect;
  reading.strict = false;
  Rows first{body, &reading, 1};
  const auto run = Run(body, 0, body.size(), Start::kRow, reading, first, false, whole, 1);
  if (first.rows.empty()) {
    // A quote that opens in the first row and does not close is not an empty input.
    const bool open = run.fault.problem == Problem::kUnterminated || (run.end == Start::kQuoted && run.open_quote_here);
    if (open) {
      const uint64_t quote = run.fault.problem == Problem::kUnterminated ? run.fault.offset : run.open_quote;
      Fail(source, "has a quote on line " + std::to_string(LineAt(sample, start + quote)) + " that is never closed" +
                       (whole ? std::string() : " in its first " + std::to_string(sample.size()) + " bytes"));
    }
    if (!whole) Fail(source, "has no line break in its first " + std::to_string(sample.size()) + " bytes");
    Fail(source, "is empty");
  }
  const size_t columns = first.rows[0].size();
  // In a file of one column, a blank line is a row with an empty field.
  if (columns == 1) reading.columns = 1;
  Values values{body, &reading, &options, options.sample_rows + 1, columns, {}, std::vector<TypeSniffer>(columns),
                std::vector<TypeSniffer>(columns)};
  Run(body, 0, body.size(), Start::kRow, reading, values, false, whole);
  const auto& head = values.first;
  if (options.header) {
    sniffed.header = *options.header;
  } else if (values.rows == 1) {
    sniffed.header = true;
  } else {
    // A header if every column is text, or if the first row does not fit the types of the rows below it.
    bool all_text = true, misfit = false;
    for (size_t c = 0; c < columns; ++c) {
      const auto below = values.below[c].Type();
      all_text = all_text && below == CsvType::kVarchar;
      const auto& field = head[c];
      if (below != CsvType::kVarchar && !IsNullField(field.text, field.quoted, below, options) &&
          !Fits(TrimSpaces(field.text), below))
        misfit = true;
    }
    sniffed.header = all_text || misfit;
  }
  sniffed.values = values.below;
  if (!sniffed.header)
    for (size_t c = 0; c < columns; ++c) sniffed.values[c].Merge(values.head[c]);
  for (const auto& sniffer : sniffed.values) sniffed.types.push_back(sniffer.Type());

  // Names: empty ones are column<n>, counted from 0, and repeated ones get _1, _2 and so on, as in DuckDB. Names repeat
  // when they are equal but for the case of ASCII letters, because SQL compares them so.
  std::set<std::string> taken;
  for (size_t c = 0; c < columns; ++c) {
    std::string name;
    if (sniffed.header) {
      if (options.latin1) {
        AppendLatin1AsUtf8(head[c].text, name);
      } else {
        name = head[c].text;
        if (!IsValidUtf8(name)) Fail(source, "has a header name that is not valid UTF-8; try encoding='latin-1'");
      }
    }
    if (name.empty()) name = "column" + std::to_string(c);
    if (taken.count(FoldAscii(name))) {
      for (size_t k = 1;; ++k) {
        std::string next = name + "_" + std::to_string(k);
        if (!taken.count(FoldAscii(next))) {
          name = std::move(next);
          break;
        }
      }
    }
    taken.insert(FoldAscii(name));
    sniffed.names.push_back(std::move(name));
  }
  if (options.all_varchar) std::fill(sniffed.types.begin(), sniffed.types.end(), CsvType::kVarchar);
  for (const auto& [name, type] : options.types) {
    auto at = std::find_if(sniffed.names.begin(), sniffed.names.end(),
                           [&](const std::string& column) { return FoldAscii(column) == FoldAscii(name); });
    if (at == sniffed.names.end()) Fail(source, "has no column named '" + name + "' to give a type");
    sniffed.types[static_cast<size_t>(at - sniffed.names.begin())] = type;
  }
  dialect.strict = options.strict_mode;
  dialect.columns = static_cast<uint32_t>(columns);
  dialect.max_line_size = options.max_line_size;
  sniffed.dialect = dialect;
  sniffed.rows_start = start;
  if (sniffed.header) {
    // The rows start after the header, which the scan never reads, so its faults are reported here: one longer than a
    // row may be, and in strict mode text after a closing quote.
    Dialect header = reading;
    header.max_line_size = options.max_line_size;
    header.strict = options.strict_mode;
    CountOnly none;
    const auto run = Run(body, 0, body.size(), Start::kRow, header, none, false, whole, 1);
    const std::string line = std::to_string(LineAt(sample, run.fault.offset + start));
    if (run.fault.problem == Problem::kLineTooLong)
      Fail(source, "line " + line + " is longer than " + std::to_string(options.max_line_size) +
                       " bytes; max_line_size allows more");
    if (run.fault.problem == Problem::kTextAfterQuote)
      Fail(source, "line " + line + ": text after the closing quote of a field; strict_mode=false keeps it");
    sniffed.rows_start = start + run.first_row_end;
  }
  sniffed.first_line = LineAt(sample, sniffed.rows_start);
  return sniffed;
}

}  // namespace quixote::detail::csv
