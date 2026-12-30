// SPDX-License-Identifier: MIT
// The public CSV API of include/quixote/csv.h.

#include "quixote/csv.h"

#include "csv/csv_scan.h"
#include "csv/options.h"
#include "csv/write.h"
#include "csv/text.h"
#include "pipeline.h"
#include "query.h"
#include "scan.h"
#include "sql/ast.h"
#include "sql/catalog.h"
#include <quixote/error.h>
#include <algorithm>
#include <iterator>
#include <limits>
#include <string>

namespace quixote {
namespace {

using detail::csv::CsvOptions;
using detail::csv::CsvType;

constexpr CsvType kTypes[] = {CsvType::kBoolean, CsvType::kBigint, CsvType::kDecimal, CsvType::kDouble,
                              CsvType::kDate, CsvType::kTime, CsvType::kTimestamp, CsvType::kTimestampNs,
                              CsvType::kTimestampTz, CsvType::kVarchar};

[[noreturn]] void Invalid(const std::string& message) { throw EngineError(ErrorCode::Invalid, message); }

CsvType CsvTypeOf(const std::string& column, const Type& type) {
  for (CsvType kind : kTypes)
    if (detail::csv::TypeOf(kind) == type) return kind;
  Invalid("types: CSV cannot read column '" + column + "' as " + type.ToString() +
          "; it reads BOOLEAN, BIGINT, DECIMAL(38, 0), DOUBLE, DATE, TIME, TIMESTAMP, TIMESTAMP WITH TIME ZONE and "
          "VARCHAR");
}

CsvOptions Internal(const CsvReadOptions& given) {
  // A line break in any of these would leave the reader in a state that neither start of a chunk assumes, so the rows
  // would depend on where chunks begin. A quote that is the delimiter could not be told from it.
  const std::pair<const char*, std::optional<char>> characters[] = {
      {"delim", given.delim}, {"quote", given.quote}, {"escape", given.escape}, {"comment", given.comment}};
  for (const auto& [name, value] : characters)
    if (value && (*value == '\n' || *value == '\r'))
      Invalid(std::string("CSV's ") + name + " cannot be a line break");
  if (given.delim && *given.delim == given.quote.value_or('"')) Invalid("CSV's delim and quote cannot be the same");
  CsvOptions options;
  options.delimiter = given.delim;
  options.quote = given.quote;
  options.escape = given.escape;
  options.comment = given.comment;
  options.header = given.header;
  options.nullstr = given.nullstr;
  options.allow_quoted_nulls = given.allow_quoted_nulls;
  for (const auto& [name, type] : given.types) options.types.emplace_back(name, CsvTypeOf(name, type));
  options.all_varchar = given.all_varchar;
  options.strict_mode = given.strict_mode;
  options.null_padding = given.null_padding;
  const std::string encoding = detail::FoldAscii(given.encoding);
  if (encoding == "latin-1" || encoding == "latin1" || encoding == "iso-8859-1") {
    options.latin1 = true;
  } else if (encoding != "utf-8" && encoding != "utf8") {
    Invalid("encoding is 'utf-8' or 'latin-1', not '" + given.encoding + "'");
  }
  if (given.sample_size == -1) {
    // The sniffer counts one row more than it samples.
    options.sample_rows = options.sample_bytes = CsvOptions::kWholeFile;
  } else if (given.sample_size <= 0) {
    Invalid("sample_size is a number of rows, or -1 for the whole file");
  } else {
    options.sample_rows = static_cast<uint64_t>(given.sample_size);
  }
  if (given.max_line_size == 0) Invalid("max_line_size is a number of bytes");
  options.max_line_size = given.max_line_size;
  return options;
}

std::string Names(const Schema& schema) {
  std::string names;
  for (const auto& field : schema.fields) names += (names.empty() ? "" : ", ") + field.name;
  return names;
}

Query FromScan(const Session& session, std::shared_ptr<detail::ScanPlan> scan) {
  return detail::QueryAccess::Make(session, std::make_shared<detail::Input>(std::move(scan)));
}

}  // namespace
}  // namespace quixote

namespace quixote::detail::csv {

CsvReadOptions NamedCsvOptions(const std::vector<FileOption>& given, std::string_view caller) {
  CsvReadOptions options;
  for (const auto& [name, value] : given) {
    const auto wrong = [&](const std::string& what) -> void { Invalid(std::string(caller) + "'s " + name + " takes " + what); };
    const auto flag = [&](bool& out) {
      if (const auto* b = std::get_if<bool>(&value)) out = *b;
      else wrong("TRUE or FALSE");
    };
    const auto character = [&](std::optional<char>& out) {
      const auto* text = std::get_if<std::string>(&value);
      if (!text) return wrong("one character, as in ','");
      // '\t' is a tab, as in DuckDB, since a SQL string has no escapes.
      if (*text == "\\t") out = '\t';
      else if (text->size() == 1) out = (*text)[0];
      else wrong("one character, as in ',', not '" + *text + "'");
    };
    const auto number = [&]() -> int64_t {
      if (const auto* n = std::get_if<int64_t>(&value)) return *n;
      wrong("a whole number");
      return 0;
    };
    if (name == "delim" || name == "sep") {
      if (options.delim) Invalid(std::string(caller) + "'s delim and sep are the same option; give one");
      character(options.delim);
    } else if (name == "quote") {
      character(options.quote);
    } else if (name == "escape") {
      character(options.escape);
    } else if (name == "comment") {
      character(options.comment);
    } else if (name == "header") {
      bool header = false;
      flag(header);
      options.header = header;
    } else if (name == "nullstr") {
      if (const auto* text = std::get_if<std::string>(&value)) options.nullstr = std::vector<std::string>{*text};
      else if (const auto* list = std::get_if<std::vector<std::string>>(&value)) options.nullstr = *list;
      else wrong("a text or a list of texts, as in ['NA', '']");
    } else if (name == "allow_quoted_nulls") {
      flag(options.allow_quoted_nulls);
    } else if (name == "types") {
      const auto* pairs = std::get_if<detail::FileOption::Pairs>(&value);
      if (!pairs) return wrong("a struct of types by column name, as in {'price': 'DOUBLE'}"), options;
      for (const auto& [column, type] : *pairs) {
        try {
          options.types.emplace_back(column, sql::ParseTypeText(type));
        } catch (const EngineError&) {
          Invalid(std::string(caller) + "'s types: '" + type + "' for column '" + column + "' is not a type");
        }
      }
    } else if (name == "all_varchar") {
      flag(options.all_varchar);
    } else if (name == "strict_mode") {
      flag(options.strict_mode);
    } else if (name == "null_padding") {
      flag(options.null_padding);
    } else if (name == "encoding") {
      if (const auto* text = std::get_if<std::string>(&value)) options.encoding = *text;
      else wrong("a text, as in 'latin-1'");
    } else if (name == "sample_size") {
      options.sample_size = number();
    } else if (name == "max_line_size") {
      const int64_t bytes = number();
      if (bytes <= 0) wrong("a positive number of bytes");
      options.max_line_size = static_cast<uint64_t>(bytes);
    } else {
      Invalid(std::string(caller) + " has no option '" + name + "'; it takes delim, sep, quote, escape, comment, "
              "header, nullstr, allow_quoted_nulls, types, all_varchar, strict_mode, null_padding, encoding, "
              "sample_size and max_line_size");
    }
  }
  return options;
}

}  // namespace quixote::detail::csv

namespace quixote {

namespace {

// The rows of files whose directories and globs are expanded already.
Query ScanExpandedCsv(const Session& session, const std::vector<std::string>& paths, CsvReadOptions given) {
  if (paths.empty()) Invalid("ScanCsv needs at least one path");
  auto options = Internal(given);
  options.most_sample_bytes = session.query_memory_limit();
  if (paths.size() == 1) return FromScan(session, detail::csv::MakeCsvScan(detail::csv::CsvInput::Open(paths[0]), options));
  std::vector<std::shared_ptr<detail::csv::CsvInput>> inputs;
  std::vector<std::shared_ptr<detail::ScanPlan>> scans;
  std::vector<detail::csv::Sniffed> sniffed(paths.size());
  for (size_t i = 0; i < paths.size(); ++i) {
    inputs.push_back(detail::csv::CsvInput::Open(paths[i]));
    scans.push_back(detail::csv::MakeCsvScan(inputs.back(), options, {}, &sniffed[i]));
  }
  // The names must agree. A column whose type no option gives gets the type of the values of all files, as if they
  // were one file; a file without a value in it does not count.
  const auto& names = sniffed[0].names;
  std::vector<detail::csv::TypeSniffer> values = sniffed[0].values;
  for (size_t i = 1; i < paths.size(); ++i) {
    if (sniffed[i].names != names)
      Invalid("CSV file '" + paths[i] + "' has the columns (" + Names(scans[i]->schema()) + "), but '" + paths[0] +
              "' has (" + Names(scans[0]->schema()) + ")");
    for (size_t c = 0; c < values.size(); ++c) values[c].Merge(sniffed[i].values[c]);
  }
  CsvOptions typed = options;
  typed.types.clear();
  typed.all_varchar = false;
  for (size_t c = 0; c < names.size(); ++c) {
    // The type of the first file is that of the options, where they give one, since they win in every file.
    const bool given = options.all_varchar || std::ranges::any_of(options.types, [&](const auto& type) {
      return detail::FoldAscii(type.first) == detail::FoldAscii(names[c]);
    });
    typed.types.emplace_back(names[c], given ? sniffed[0].types[c] : values[c].Type());
  }
  std::vector<Query> parts;
  for (size_t i = 0; i < paths.size(); ++i) {
    bool differs = false;
    for (size_t c = 0; c < names.size(); ++c) differs |= sniffed[i].types[c] != typed.types[c].second;
    // A file whose types are not the common ones is sniffed again with those types given.
    parts.push_back(FromScan(session, differs ? detail::csv::MakeCsvScan(inputs[i], typed) : scans[i]));
  }
  return detail::UnionAllInOrder(parts);
}

}  // namespace

Query ScanCsv(const Session& session, const std::string& path, CsvReadOptions options) {
  return ScanCsv(session, std::vector<std::string>{path}, std::move(options));
}

Query ScanCsv(const Session& session, const std::vector<std::string>& paths, CsvReadOptions options) {
  if (paths.empty()) Invalid("ScanCsv needs at least one path");
  std::vector<std::string> expanded;
  for (const auto& path : paths) {
    auto files = detail::CatalogAccess::ExpandFilePath(path, "csv");
    expanded.insert(expanded.end(), std::make_move_iterator(files.begin()), std::make_move_iterator(files.end()));
  }
  return ScanExpandedCsv(session, expanded, std::move(options));
}

void EnableCsvSql(Session& session) {
  detail::FileFormatSqlHooks hooks;
  hooks.scan = [](const Session& s, const std::vector<std::string>& paths, const detail::FileScanOptions& options,
                  const std::shared_ptr<const detail::OpenedFiles>&) {
    return ScanExpandedCsv(s, paths, detail::csv::NamedCsvOptions(options.options, "read_csv"));
  };
  hooks.inspect = [](const Session& s, const std::vector<std::string>& paths) {
    return ScanExpandedCsv(s, paths, {}).schema();
  };
  hooks.write = [](const Query& query, const std::string& path, const detail::FileWriteOptions& written,
                   ExecutionOptions execution, const std::function<bool()>& cancelled) {
    CsvWriteOptions options;
    options.overwrite = written.overwrite;
    if (written.delimiter) options.delim = *written.delimiter;
    if (written.header) options.header = *written.header;
    return detail::csv::StartWrite(query, detail::OpenWriteFile(path, options.overwrite, cancelled, detail::kCsvFile),
                                   options, execution);
  };
  detail::CatalogAccess::SetFormatHooks(session, "csv", std::move(hooks));
}

}  // namespace quixote
