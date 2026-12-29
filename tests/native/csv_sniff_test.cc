// SPDX-License-Identifier: MIT
#include "check.h"
#include "csv/sniff.h"
#include <quixote/error.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace quixote::detail::csv;
using T = CsvType;

namespace {

std::filesystem::path folder;

std::string Bytes(const std::string& name) {
  std::ifstream in(folder / name, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

Sniffed Of(const std::string& name, const CsvOptions& options = {}) {
  const auto text = Bytes(name);
  return Sniff({text.data(), text.size()}, true, options, name);
}

std::string Error(const std::string& name, const CsvOptions& options = {}) {
  try {
    Of(name, options);
  } catch (const quixote::EngineError& error) {
    CHECK(error.code() == quixote::ErrorCode::Invalid);
    return error.what();
  }
  return {};
}

bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

using Names = std::vector<std::string>;
using Types = std::vector<CsvType>;

}  // namespace

int main(int argc, char** argv) {
  CHECK(argc == 2);
  folder = argv[1];
  const Names plain_names{"id", "name", "score", "day", "flag"};
  const Types plain_types{T::kBigint, T::kVarchar, T::kDouble, T::kDate, T::kBoolean};

  // The messy quirks keep the plain file's dialect, header, names and types.
  for (std::string name : {"plain", "quoted_delimiter", "embedded_newline", "escaped_quote", "crlf", "utf8", "bom",
                           "all_quoted", "no_final_newline", "lone_cr", "mixed_endings", "blank_lines"}) {
    const auto sniffed = Of(name + ".csv");
    CHECK(sniffed.dialect.delimiter == ',');
    CHECK(sniffed.dialect.escape == '"');
    CHECK(sniffed.header);
    CHECK(sniffed.names == plain_names);
    CHECK(sniffed.types == plain_types);
    CHECK(sniffed.dialect.columns == 5);
  }
  CHECK(Of("bom.csv").data_start == 3);
  CHECK(Of("plain.csv").data_start == 0);
  CHECK(Of("plain.csv").rows_start == 23);
  CHECK(Of("plain.csv").first_line == 2);
  CHECK(Of("plain.csv", {.header = false}).rows_start == 0);
  CHECK(Of("crlf.csv").rows_start == 24);
  CHECK(Of("sep_line.csv").first_line == 3);
  CHECK(Of("comment.csv", {.comment = '#'}).first_line == 3);
  CHECK(Contains(Error("plain.csv", {.max_line_size = 10}), "line 1 is longer than 10 bytes"));
  {
    // A fault in the header, which the scan never reads, and a quote that opens after a sep= line.
    auto text = [](std::string_view csv, const CsvOptions& options = {}) {
      return Sniff({csv.data(), csv.size()}, true, options, "inline");
    };
    auto error = [&](std::string_view csv, const CsvOptions& options = {}) -> std::string {
      try {
        text(csv, options);
      } catch (const quixote::EngineError& e) {
        return e.what();
      }
      return {};
    };
    CHECK(Contains(error("\"a\"b,c\n1,2\n"), "line 1: text after the closing quote"));
    CHECK(text("\"a\"b,c\n1,2\n", {.strict_mode = false}).names[0] == "ab");
    CHECK(text("\"a\"\"b\",c\n1,2\n").names[0] == "a\"b");
    CHECK(Contains(error("sep=;\n\"id;name\n1;a\n"), "quote on line 2"));
    // A sep= line may not name the quote or a line break, unless a delimiter is given.
    CHECK(Contains(error("sep=\"\na\"b\n1\"2\n"), "sep= line whose delimiter is a line break or the quote"));
    CHECK(Contains(error("sep=|\na|b\n", {.quote = '|'}), "sep= line whose delimiter is a line break or the quote"));
    CHECK(Contains(error("sep=\r\na,b\n"), "sep= line whose delimiter is a line break or the quote"));
    CHECK(text("sep=\"\na,b\n1,2\n", {.delimiter = ','}).names[1] == "b");
    // In a file of one column a blank first line is the header, and the rows start after it.
    const auto blank = text("\nfoo\nbar\n");
    CHECK(blank.header && blank.names[0] == "column0" && blank.rows_start == 1 && blank.first_line == 2);
    CHECK(Contains(error("\xef\xbb\xbf\"id,name\n1,a\n"), "quote on line 1"));
  }

  // Dialects.
  CHECK(Of("semicolon.csv").dialect.delimiter == ';');
  CHECK(Of("tab.tsv").dialect.delimiter == '\t');
  CHECK(Of("pipe.csv").dialect.delimiter == '|');
  {
    const auto sniffed = Of("sep_line.csv");
    CHECK(sniffed.dialect.delimiter == ';');
    CHECK(sniffed.names == plain_names);
    CHECK(sniffed.data_start == 6);
  }
  CHECK(Of("semicolon.csv", {.delimiter = ','}).names.size() == 1);
  CHECK(Of("backslash_escape.csv").dialect.escape == '\\');
  CHECK(Of("escaped_quote.csv").dialect.escape == '"');
  {
    const auto sniffed = Of("comment.csv", {.comment = '#'});
    CHECK(sniffed.names == plain_names);
    CHECK(sniffed.types == plain_types);
    // Without comments, the comment line is a header of one field.
    CHECK(Of("comment.csv").names == Names{"# exported 2024-01-02"});
  }
  {
    const auto sniffed = Of("plain.csv", {.header = false});
    CHECK(!sniffed.header);
    CHECK((sniffed.names == Names{"column0", "column1", "column2", "column3", "column4"}));
    CHECK(sniffed.types == Types(5, T::kVarchar));
  }

  // NULLs leave types alone; the tokens only in typed columns.
  CHECK((Of("empty_fields.csv").types == Types{T::kBigint, T::kVarchar, T::kDouble}));
  CHECK((Of("empty_fields.csv", {.allow_quoted_nulls = false}).types == Types{T::kBigint, T::kVarchar, T::kVarchar}));
  CHECK((Of("na_tokens.csv").types == Types{T::kBigint, T::kDouble, T::kVarchar}));
  CHECK((Of("na_tokens.csv", {.nullstr = std::vector<std::string>{""}}).types == Types{T::kBigint, T::kVarchar, T::kVarchar}));
  CHECK((Of("spaces.csv").types[1] == T::kDouble));

  // Rows and header names.
  CHECK((Of("header_names.csv").names == Names{"a", "column1", "a_1", "b", "a_2"}));
  {
    const auto sniffed = Of("header_only.csv");
    CHECK(sniffed.header);
    CHECK((sniffed.names == Names{"a", "b"}));
    CHECK((sniffed.types == Types{T::kVarchar, T::kVarchar}));
  }
  CHECK((Of("trailing_delimiter.csv").names == Names{"a", "b", "column2"}));
  CHECK(Of("short_rows.csv").dialect.columns == 3);
  CHECK(Of("long_rows.csv").dialect.columns == 2);
  {
    const auto sniffed = Of("one_column_blank.csv");
    CHECK(sniffed.names == Names{"x"});
    CHECK(sniffed.types == Types{T::kVarchar});
  }

  // Types.
  CHECK((Of("types.csv").types ==
         Types{T::kBoolean, T::kBigint, T::kDouble, T::kDate, T::kTimestamp, T::kTimestampTz, T::kVarchar}));
  CHECK(Of("big_integer.csv").types == Types{T::kDecimal});
  CHECK(Of("leading_zeros.csv").types[0] == T::kVarchar);
  CHECK(Of("big_and_fraction.csv").types == Types{T::kVarchar});
  CHECK((Of("times.csv").types == Types{T::kTime, T::kTimestampNs, T::kTimestamp}));
  CHECK(Of("plain.csv", {.all_varchar = true}).types == Types(5, T::kVarchar));
  CHECK(Of("plain.csv", {.types = {{"id", T::kVarchar}}}).types[0] == T::kVarchar);
  CHECK(Contains(Error("plain.csv", {.types = {{"nope", T::kVarchar}}}), "no column named 'nope'"));

  // Names that differ only in case repeat, as SQL compares them; types match names so too.
  {
    std::string text = "id,ID,Id\n1,2,3\n";
    const auto sniffed = Sniff({text.data(), text.size()}, true, {.types = {{"iD", T::kVarchar}}}, "t");
    CHECK((sniffed.names == Names{"id", "ID_1", "Id_2"}));
    CHECK(sniffed.types[0] == T::kVarchar);
  }
  // A Latin-1 header is transcoded; one that is not valid UTF-8 otherwise is an error.
  {
    std::string text = "id,caf\xe9\n1,x\n";
    CHECK((Sniff({text.data(), text.size()}, true, {.latin1 = true}, "t").names == Names{"id", "caf\xc3\xa9"}));
    try {
      Sniff({text.data(), text.size()}, true, {}, "t");
      CHECK(false);
    } catch (const quixote::EngineError& error) {
      CHECK(Contains(error.what(), "not valid UTF-8"));
    }
  }
  // A quote that opens in the first row and never closes says so.
  {
    std::string text = "\"id,name\n1,a\n";
    try {
      Sniff({text.data(), text.size()}, true, {}, "t");
      CHECK(false);
    } catch (const quixote::EngineError& error) {
      CHECK(Contains(error.what(), "quote on line 1 that is never closed"));
    }
  }

  // What the sniffer refuses.
  CHECK(Contains(Error("empty.csv"), "is empty"));
  CHECK(Contains(Error("utf16.csv"), "is UTF-16"));
  CHECK(Contains(Error("utf16_no_bom.csv"), "UTF-16"));
  // Invalid UTF-8 is the scan's to report, for the rows that a query reads.
  CHECK(Of("invalid_utf8.csv").names.size() == 2);
}
