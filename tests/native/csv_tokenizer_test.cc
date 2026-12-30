// SPDX-License-Identifier: MIT
#include "check.h"
#include "csv/resolve.h"
#include "csv/tokenizer.h"
#include <cstdio>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace quixote::detail::csv;

namespace {

using Rows = std::vector<std::vector<std::string>>;

struct Collect {
  static constexpr bool kEmits = true;
  std::span<const char> bytes;
  const Dialect* dialect;
  Rows rows;
  std::vector<std::string> row;
  std::string scratch;
  void Field(uint64_t begin, uint64_t end, uint8_t flags) {
    row.emplace_back(Decode(bytes, begin, end, flags, *dialect, scratch));
  }
  void EndRow() { rows.push_back(std::exchange(row, {})); }
};

struct Parsed {
  Rows rows;
  RunResult result;
};

Parsed Parse(std::string_view text, const Dialect& dialect = {}) {
  std::span<const char> bytes(text.data(), text.size());
  Collect out{bytes, &dialect};
  auto result = Run(bytes, 0, text.size(), Start::kRow, dialect, out, true, true);
  return {std::move(out.rows), result};
}

Rows Expect(std::initializer_list<std::vector<std::string>> rows) { return Rows(rows); }

// Places where a chunk may start: right after \n, or after a \r that no \n follows.
std::vector<uint64_t> Boundaries(std::string_view text) {
  std::vector<uint64_t> out;
  for (uint64_t i = 0; i + 1 < text.size(); ++i)
    if (text[i] == '\n' || (text[i] == '\r' && text[i + 1] != '\n')) out.push_back(i + 1);
  return out;
}

// Reads `text` in chunks that start at `cuts`, as the scan does: pass 1 from both states, resolution in order, then
// pass 2 of each chunk from its first row. Rows, fields and the first fault must be those of one run.
void CheckChunked(std::string_view text, const std::vector<uint64_t>& cuts, const Dialect& dialect) {
  const auto whole = Parse(text, dialect);
  std::span<const char> bytes(text.data(), text.size());
  std::vector<uint64_t> starts{0};
  starts.insert(starts.end(), cuts.begin(), cuts.end());
  Resolver resolver(dialect);
  Collect out{bytes, &dialect};
  bool rows_in_order = true;
  for (size_t c = 0; c < starts.size() && !resolver.failed(); ++c) {
    const uint64_t begin = starts[c];
    const bool last = c + 1 == starts.size();
    const uint64_t end = last ? text.size() : starts[c + 1];
    CountOnly none;
    const auto from_row = Run(bytes.first(end), begin, end, Start::kRow, dialect, none, false, last);
    const auto from_quoted = Run(bytes.first(end), begin, end, Start::kQuoted, dialect, none, false, last);
    const auto chunk = resolver.Add(begin, end, from_row, from_quoted, last);
    if (resolver.failed() || !chunk.has_row) continue;
    // Pass 2 starts at the chunk's first row and finishes a row that goes on into later chunks.
    rows_in_order = rows_in_order && chunk.row == out.rows.size();
    Run(bytes, chunk.offset, end, Start::kRow, dialect, out, true, true);
  }
  const Fault& fault = resolver.fault();
  const Fault& expected = whole.result.fault;
  const bool same = fault.problem == expected.problem &&
                    (fault.problem == Problem::kNone
                         ? resolver.rows() == whole.result.rows && out.rows == whole.rows && rows_in_order
                         : fault.offset == expected.offset && fault.row == expected.row && fault.fields == expected.fields &&
                               (fault.problem != Problem::kLineTooLong ||
                                QuoteOpenAtLimit(bytes, fault.offset, dialect) ==
                                    (whole.result.open_quote_here ? std::optional(whole.result.open_quote) : std::nullopt)));
  if (!same) {
    std::string shown;
    for (char ch : text) shown += ch == '\n' ? std::string("\\n") : ch == '\r' ? std::string("\\r") : std::string(1, ch);
    std::fprintf(stderr, "text: %s\ncuts:", shown.c_str());
    for (auto cut : cuts) std::fprintf(stderr, " %llu", static_cast<unsigned long long>(cut));
    std::fprintf(stderr, "\nrows %llu vs %llu; fault %d at %llu row %llu fields %llu vs %d at %llu row %llu fields %llu\n",
                 static_cast<unsigned long long>(resolver.rows()), static_cast<unsigned long long>(whole.result.rows),
                 int(fault.problem), static_cast<unsigned long long>(fault.offset), static_cast<unsigned long long>(fault.row),
                 static_cast<unsigned long long>(fault.fields), int(expected.problem),
                 static_cast<unsigned long long>(expected.offset), static_cast<unsigned long long>(expected.row),
                 static_cast<unsigned long long>(expected.fields));
  }
  CHECK(same);
}

void CheckEveryCut(std::string_view text, const Dialect& dialect = {}) {
  const auto cuts = Boundaries(text);
  CheckChunked(text, cuts, dialect);
  for (uint64_t cut : cuts) CheckChunked(text, {cut}, dialect);
  for (size_t a = 0; a < cuts.size(); ++a)
    for (size_t b = a + 1; b < cuts.size(); ++b) CheckChunked(text, {cuts[a], cuts[b]}, dialect);
}

std::string Quote(const std::string& field) {
  std::string out = "\"";
  for (char c : field) {
    if (c == '"') out += '"';
    out += c;
  }
  return out + '"';
}

}  // namespace

int main() {
  // The quirks of csv-cli-bench's messy check.
  CHECK(Parse("a,b\n1,2\n").rows == Expect({{"a", "b"}, {"1", "2"}}));
  CHECK(Parse("a,b\r\n1,2\r\n").rows == Expect({{"a", "b"}, {"1", "2"}}));
  CHECK(Parse("a,b\n1,2").rows == Expect({{"a", "b"}, {"1", "2"}}));
  CHECK(Parse("a,b\r1,2\r").rows == Expect({{"a", "b"}, {"1", "2"}}));
  CHECK(Parse("a,b\n1,\"x,y\"\n").rows == Expect({{"a", "b"}, {"1", "x,y"}}));
  CHECK(Parse("a\n\"one\ntwo\"\n\"three\r\nfour\"\n").rows == Expect({{"a"}, {"one\ntwo"}, {"three\r\nfour"}}));
  CHECK(Parse("a\n\"say \"\"hi\"\"\"\n").rows == Expect({{"a"}, {"say \"hi\""}}));
  CHECK(Parse("\"a\",\"b\"\n\"1\",\"\"\n").rows == Expect({{"a", "b"}, {"1", ""}}));
  CHECK(Parse("a,b\n1,2\r3,4\r\n5,6\n").rows == Expect({{"a", "b"}, {"1", "2"}, {"3", "4"}, {"5", "6"}}));

  // Empty fields and a trailing delimiter, also where the input ends without a terminator.
  CHECK(Parse("1,,\n").rows == Expect({{"1", "", ""}}));
  CHECK(Parse("a,b,\n").rows == Expect({{"a", "b", ""}}));
  CHECK(Parse("1,2,").rows == Expect({{"1", "2", ""}}));
  CHECK(Parse("\"a\",").rows == Expect({{"a", ""}}));

  // A quote inside an unquoted field is a character. Spaces around a quoted field are dropped, others kept.
  CHECK(Parse("1,5\" pipe\n").rows == Expect({{"1", "5\" pipe"}}));
  CHECK(Parse("1, \"x,y\" ,2\n").rows == Expect({{"1", "x,y", "2"}}));
  CHECK(Parse(" a , b \n").rows == Expect({{" a ", " b "}}));
  CHECK(Parse("a\t\"b\"\n", {.delimiter = '\t'}).rows == Expect({{"a", "b"}}));

  // Text after a closing quote: an error that points at it, or appended when lenient, as Python's csv does.
  {
    auto strict = Parse("1,\"a\"b\n");
    CHECK(strict.result.fault.problem == Problem::kTextAfterQuote);
    CHECK(strict.result.fault.offset == 5);
    CHECK(Parse("1,\"a\"b\n", {.strict = false}).rows == Expect({{"1", "ab"}}));
    CHECK(Parse("\"a\" b,c\n", {.strict = false}).rows == Expect({{"a b", "c"}}));
  }

  // Backslash escapes, given.
  {
    Dialect backslash{.escape = '\\'};
    CHECK(Parse("1,\"say \\\"hi\\\"\"\n2,\"back\\\\slash\"\n", backslash).rows ==
          Expect({{"1", "say \"hi\""}, {"2", "back\\slash"}}));
    // With doubled quotes, the same file fails, which is what keeps a wrong escape from changing values.
    CHECK(Parse("1,\"say \\\"hi\\\"\"\n").result.fault.problem == Problem::kTextAfterQuote);
    CheckEveryCut("1,\"a\\\nb\"\n2,\"c\\\"\nd\"\n", backslash);
  }

  // Comments end at any line terminator; they are not rows.
  {
    Dialect hash{.comment = '#', .has_comment = true};
    auto parsed = Parse("# note\nid,name\n# another\r1,a\n", hash);
    CHECK(parsed.rows == Expect({{"id", "name"}, {"1", "a"}}));
    CHECK(parsed.result.rows == 2);
    CheckEveryCut("# note\nid,name\n# x\r1,a\n# y\r\n2,b\n", hash);
  }

  // Blank lines: skipped, unless the file has one column, where each is a row with an empty field.
  CHECK(Parse("a,b\n\n1,2\n\r\n3,4\n").rows == Expect({{"a", "b"}, {"1", "2"}, {"3", "4"}}));
  CHECK(Parse("x\na\n\nb\n\n", {.columns = 1}).rows == Expect({{"x"}, {"a"}, {""}, {"b"}, {""}}));
  CheckEveryCut("x\na\n\nb\n\n", {.columns = 1});

  // Too many fields, with the start of the row and how many there are; dropped when lenient; short rows are fine.
  {
    auto parsed = Parse("a,b\n1,2\n3,4,5\n", {.columns = 2});
    CHECK(parsed.result.fault.problem == Problem::kTooManyFields);
    CHECK(parsed.result.fault.offset == 8);
    CHECK(parsed.result.fault.row == 2);
    CHECK(parsed.result.fault.fields == 3);
    CHECK(Parse("a,b\n3,4,5\n", {.strict = false, .columns = 2}).rows == Expect({{"a", "b"}, {"3", "4"}}));
    CHECK(Parse("a,b,c\n1\n", {.columns = 3}).rows == Expect({{"a", "b", "c"}, {"1"}}));
    // Across a boundary inside a quoted field.
    CheckEveryCut("a,b\n1,\"x\ny\"\n\"p\nq\",2,3\n", {.columns = 2});
  }

  // A line longer than the limit; one of exactly the limit passes, also at the end of the input. A quote that never
  // closes fails at the limit, not at the end of the input, and in any chunks.
  CHECK(Parse("a\nhello\n", {.max_line_size = 4}).result.fault.problem == Problem::kLineTooLong);
  CHECK(Parse("a\nhell\n", {.max_line_size = 4}).result.fault.problem == Problem::kNone);
  CHECK(Parse("a\nhell\r\n", {.max_line_size = 4}).result.fault.problem == Problem::kNone);
  CHECK(Parse("a\nhell", {.max_line_size = 4}).result.fault.problem == Problem::kNone);
  CHECK(Parse("a\nhello", {.max_line_size = 4}).result.fault.problem == Problem::kLineTooLong);
  {
    auto parsed = Parse("a\n\"open\nmore\n", {.max_line_size = 4});
    CHECK(parsed.result.fault.problem == Problem::kLineTooLong);
    CHECK(parsed.result.fault.offset == 2);
    CHECK(parsed.result.open_quote_here && parsed.result.open_quote == 2);
    for (uint64_t limit : {1, 3, 4, 5, 6, 8, 9, 10, 11, 12, 20})
      for (std::string_view text : {"\"a\nb\",\"c\nd", "\"a\nb\",c\nd\n", "a\n\"open\nmore\n", "a,b\n1,\"x\ny\nz\"\n2,3\n", "a\n\"\n\n\n\n\"", "x\r\"a\rb\"\r\"c\"d\r"})
        CheckEveryCut(text, {.max_line_size = limit});
  }

  // A quote that never closes names the quote.
  {
    auto parsed = Parse("a\n1\n\"open\nmore\n");
    CHECK(parsed.result.fault.problem == Problem::kUnterminated);
    CHECK(parsed.result.fault.offset == 4);
    CheckEveryCut("a\n1\n\"open\nmore\n");
    CheckEveryCut("a,b\n1,\"x\ny\n");
    // The row closes its first quoted field and opens another without ending: the error names the second quote.
    CheckEveryCut("\"a\nb\",\"c\nd");
    CheckChunked("\"a\nb\",\"c\nd", {3, 9}, {});
    CHECK(Parse("\"a\nb\",\"c\nd").result.fault.offset == 6);
  }

  // A row that runs past the end of a run and ends in \r\n: the next row starts after the \n.
  {
    std::string_view text = "x\n\"a\nb\"\r\n\"c\"\r\n";
    CountOnly none;
    auto run = Run(std::span<const char>(text.data(), text.size()), 2, 5, Start::kRow, {.columns = 1}, none, true, true);
    CHECK(run.rows == 1);
    CHECK(run.last_row_end == 9);
    CHECK(run.first_row_end == 9);
  }

  // A comment line is as bounded as a row: one longer than max_line_size fails where it starts.
  {
    std::string_view text = "a\n#1234567890\nb\n";
    std::span<const char> bytes(text.data(), text.size());
    Dialect hash{.comment = '#', .has_comment = true};
    hash.max_line_size = 5;
    CountOnly none;
    const auto run = Run(bytes, 0, text.size(), Start::kRow, hash, none, false, true);
    CHECK(run.fault.problem == Problem::kLineTooLong);
    CHECK(run.fault.offset == 2);
    hash.max_line_size = 11;
    CHECK(Run(bytes, 0, text.size(), Start::kRow, hash, none, false, true).fault.problem == Problem::kNone);
  }

  // A row limit stops at the start of the next row, past a \r\n, and a run from there goes on.
  {
    std::string_view text = "a\r\n\"x\ny\"\r\nb\r\n# note\nc";
    std::span<const char> bytes(text.data(), text.size());
    const Dialect hash{.comment = '#', .has_comment = true};
    Rows rows;
    uint64_t at = 0;
    for (int calls = 0; calls < 10 && at < text.size(); ++calls) {
      Collect out{bytes, &hash};
      const auto run = Run(bytes, at, text.size(), Start::kRow, hash, out, true, true, 1);
      CHECK(run.rows <= 1);
      rows.insert(rows.end(), out.rows.begin(), out.rows.end());
      if (!run.row_ended) break;
      at = run.last_row_end;
    }
    CHECK(rows == Expect({{"a"}, {"x\ny"}, {"b"}, {"c"}}));
  }

  // Every boundary of the messy quirks gives the rows of one run.
  for (std::string_view text : {"a,b\n1,\"x,y\"\n2,\"p\nq\"\n", "a\r\n\"one\r\ntwo\"\r\n3\r\n", "a,b\r1,2\r\"x\ry\",3\r",
                                "a\n\"\"\"\n\"\"\"\n\"\n", "a,b\n1,\"\n\n\"\n\n2,3", "\"a\nb\nc\"\n1\n\"\n\"\n"})
    CheckEveryCut(text);

  // Random files: written with quotes where needed, they read back field for field, whatever the chunks.
  std::mt19937_64 random(20261229);
  const std::string alphabet = "ab,\"\n\r \t;x";
  for (int round = 0; round < 3000; ++round) {
    const size_t columns = 1 + random() % 4;
    Rows rows;
    std::string text;
    const size_t count = 1 + random() % 5;
    for (size_t r = 0; r < count; ++r) {
      std::vector<std::string> row;
      for (size_t c = 0; c < columns; ++c) {
        std::string field;
        const size_t length = random() % 5;
        for (size_t k = 0; k < length; ++k) field += alphabet[random() % alphabet.size()];
        // A field that starts with spaces and then a quote cannot be written plain; nor can an empty only field.
        const bool plain = field.find_first_of(",\"\n\r") == std::string::npos &&
                           (field.empty() ? columns > 1 : field.find_first_not_of(" \t") != std::string::npos);
        const bool quote = !plain || random() % 4 == 0;
        // Spaces around a quoted field are dropped by the reader, so leading and trailing spaces need quotes.
        if (c) text += ',';
        text += quote ? Quote(field) : field;
        row.push_back(field);
      }
      const char* ends[] = {"\n", "\r\n", "\r"};
      if (r + 1 < count || random() % 2) text += ends[random() % 3];
      rows.push_back(row);
    }
    const auto parsed = Parse(text, {.columns = static_cast<uint32_t>(columns)});
    CHECK(parsed.result.fault.problem == Problem::kNone);
    CHECK(parsed.rows == rows);
    const auto cuts = Boundaries(text);
    CheckChunked(text, cuts, {.columns = static_cast<uint32_t>(columns)});
    if (!cuts.empty()) CheckChunked(text, {cuts[random() % cuts.size()]}, {.columns = static_cast<uint32_t>(columns)});
  }
}
