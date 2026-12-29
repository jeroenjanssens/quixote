// SPDX-License-Identifier: MIT
// The parallel CSV scan reads the same rows, in order, and the same first error, wherever its chunks start.
#include "check.h"
#include "csv/csv_scan.h"
#include "pipeline.h"
#include "query.h"
#include "runtime_factory.h"
#include "scan.h"
#include <quixote/error.h>
#include <quixote/query.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using namespace quixote;
using namespace quixote::detail;
using namespace quixote::detail::csv;

namespace {

std::filesystem::path folder;

std::string Bytes(const std::string& name) {
  std::ifstream in(folder / name, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

struct Answer {
  std::vector<std::string> rows;  // fields joined by |, NULL as \N
  std::string error;
  Schema schema;
};

std::vector<std::string> Text(const Table& table) {
  std::vector<std::string> rows;
  for (const auto& batch : table.batches()) {
    const auto columns = Columns(batch);
    for (uint64_t r = 0; r < batch.num_rows(); ++r) {
      std::string row;
      for (size_t c = 0; c < columns.size(); ++c) {
        const auto& column = columns[c];
        const uint64_t i = column.offset + r;
        if (c) row += '|';
        if (column.validity.size() && !((std::to_integer<unsigned>(column.validity.data()[i / 8]) >> (i % 8)) & 1)) {
          row += "\\N";
          continue;
        }
        const auto* offsets = reinterpret_cast<const int32_t*>(column.offsets.data());
        row.append(reinterpret_cast<const char*>(column.values.data()) + offsets[i], offsets[i + 1] - offsets[i]);
      }
      rows.push_back(std::move(row));
    }
  }
  return rows;
}

// Reads the text through a query, every column cast to text so that rows compare as strings.
Answer Read(const std::string& text, const CsvOptions& options, uint64_t chunk, size_t threads,
            std::optional<uint64_t> limit = {}, bool count = false) {
  if (std::getenv("CSV_SCAN_TRACE"))
    std::cerr << "read chunk " << chunk << " threads " << threads << " limit " << (limit ? *limit : -1) << " count "
              << count << " of " << text.size() << " bytes\n";
  Answer answer;
  try {
    auto scan = MakeCsvScan(CsvInput::FromText(text, "test.csv"), options, {.chunk_bytes = chunk});
    answer.schema = scan->schema();
    Session session(MakeTestRuntime({threads, 1, uint64_t{1} << 30}), uint64_t{512} << 20);
    auto query = QueryAccess::Make(session, std::make_shared<Input>(scan));
    if (count) {
      const auto table = query.GroupBy({}, {CountRows().Alias("n")}).Select({Col("n").Cast(Type::Utf8)}).Collect();
      answer.rows = Text(table);
      return answer;
    }
    std::vector<Expr> cast;
    for (const auto& field : scan->schema().fields) cast.push_back(Col(field.name).Cast(Type::Utf8).Alias(field.name));
    query = query.Select(cast);
    if (limit) query = query.Limit(*limit);
    answer.rows = Text(query.Collect());
  } catch (const EngineError& error) {
    answer.error = error.what();
  }
  return answer;
}

void Same(const Answer& got, const Answer& want, const std::string& what) {
  if (got.rows != want.rows || got.error != want.error) {
    std::cerr << what << "\n  got " << got.rows.size() << " rows, error '" << got.error << "'\n  want "
              << want.rows.size() << " rows, error '" << want.error << "'\n";
    for (size_t r = 0; r < std::max(got.rows.size(), want.rows.size()); ++r) {
      const auto g = r < got.rows.size() ? got.rows[r] : "<none>";
      const auto w = r < want.rows.size() ? want.rows[r] : "<none>";
      if (g != w) {
        std::cerr << "  first difference at row " << r << ": '" << g << "' vs '" << w << "'\n";
        break;
      }
    }
  }
  CHECK(got.rows == want.rows);
  CHECK(got.error == want.error);
}

// Every chunk size from 1 byte up, with one and with four threads, gives the answer of one chunk.
void EverywhereSame(const std::string& text, const CsvOptions& options, const std::string& what) {
  const auto want = Read(text, options, uint64_t{1} << 40, 1);
  const auto want_count = Read(text, options, uint64_t{1} << 40, 1, {}, true);
  if (want.error.empty()) CHECK(want_count.rows == std::vector<std::string>{std::to_string(want.rows.size())});
  for (uint64_t chunk : {1, 2, 3, 5, 7, 11, 16, 31, 64}) {
    for (size_t threads : {1, 4}) {
      Same(Read(text, options, chunk, threads), want, what + " chunk " + std::to_string(chunk) + " threads " +
                                                          std::to_string(threads));
      // count(*) converts no column, so it meets only structural errors (docs/design/csv.md).
      Same(Read(text, options, chunk, threads, {}, true), want_count, what + " count chunk " + std::to_string(chunk));
    }
    for (uint64_t limit : {0, 1, 2, 5}) {
      // The rows before the limit, and no error from a row past it.
      const auto expected = Read(text, options, uint64_t{1} << 40, 1, limit);
      if (want.error.empty()) {
        CHECK(expected.error.empty());
        CHECK(expected.rows == std::vector<std::string>(want.rows.begin(),
                                                        want.rows.begin() + std::min<size_t>(limit, want.rows.size())));
      }
      Same(Read(text, options, chunk, 4, limit), expected, what + " limit " + std::to_string(limit));
    }
  }
}

std::string RandomCsv(std::mt19937_64& random) {
  static const char* pieces[] = {"a", "bc", "1", "-2", "3.5", "\"q\"", "\"x,y\"", "\"l\nm\"", "\"d\"\"q\"", "",
                                 "2024-01-02", "true", "NA", " ", "\"\"", "\"r\r\ns\""};
  const char* ends[] = {"\n", "\r\n", "\r"};
  std::string text = "h1,h2,h3\n";
  const int rows = std::uniform_int_distribution<int>(0, 12)(random);
  for (int r = 0; r < rows; ++r) {
    const int fields = std::uniform_int_distribution<int>(1, 100)(random) <= 95 ? 3 : 2;
    for (int f = 0; f < fields; ++f) {
      if (f) text += ',';
      text += pieces[std::uniform_int_distribution<size_t>(0, std::size(pieces) - 1)(random)];
    }
    if (r + 1 < rows || random() % 2) text += ends[std::uniform_int_distribution<int>(0, 2)(random)];
  }
  // A fault now and then: a stray quote, too many fields or an unclosed quote.
  switch (random() % 12) {
    case 0: text += "\"u\"v,1,2\n"; break;
    case 1: text += "1,2,3,4\n"; break;
    case 2: text += "\"never"; break;
    case 3: text += "1,2,\xff\n"; break;
    default: break;
  }
  return text;
}



}  // namespace

int main(int argc, char** argv) {
  CHECK(argc == 2 || argc == 4);
  folder = argv[1];
  if (argc == 4) {
    // csv_scan_test <folder> <file> <times>: reads one file again and again, every column text.
    std::ifstream in(argv[2], std::ios::binary);
    const std::string csv{std::istreambuf_iterator<char>(in), {}};
    CsvOptions text;
    text.all_varchar = true;
    for (int i = 0; i < std::atoi(argv[3]); ++i) EverywhereSame(csv, text, argv[2]);
    return 0;
  }

  // The rows of plain.csv, as their text.
  {
    const auto answer = Read(Bytes("plain.csv"), {}, 7, 4);
    CHECK(answer.error.empty());
    CHECK(answer.schema.fields.size() == 5);
    CHECK(answer.schema.fields[0].type == Type::Int64);
    CHECK(answer.schema.fields[1].type == Type::Utf8);
    CHECK(answer.schema.fields[2].type == Type::Float64);
    CHECK(answer.schema.fields[3].type == Type::Date32);
    CHECK(answer.schema.fields[4].type == Type::Boolean);
    CHECK(answer.rows.size() == 3);
    CHECK(answer.rows[0] == "1|ada lovelace|12.5|2024-01-02|true");
  }

  // Every fixture that reads, and every one that fails, the same way wherever chunks start.
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    if (entry.path().extension() != ".csv") continue;
    const auto name = entry.path().filename().string();
    if (name == "empty.csv" || name.starts_with("utf16")) continue;  // fail while sniffing
    if (std::getenv("CSV_SCAN_TRACE")) std::cerr << name << "\n";
    if (const char* only = std::getenv("CSV_SCAN_ONLY"); only && name != only) continue;
    EverywhereSame(Bytes(name), {}, name);
  }

  // Errors name the line, in file order, for every chunk size.
  {
    const auto unterminated = Read(Bytes("unterminated.csv"), {}, 3, 4);
    CHECK(unterminated.error.find("the quote that opens on line 3 is never closed") != std::string::npos);
    const auto utf8 = Read(Bytes("invalid_utf8.csv"), {}, 3, 4);
    CHECK(utf8.error.find("line 3: invalid UTF-8") != std::string::npos);
    const auto stray = Read(Bytes("stray_quote.csv"), {}, 2, 4);
    CHECK(stray.error.find("line 3: text after the closing quote") != std::string::npos);
    const auto long_rows = Read(Bytes("long_rows.csv"), {}, 5, 4);
    CHECK(long_rows.error.find("line 3 has 3 fields, but the header has 2") != std::string::npos);
    CsvOptions bigint;
    bigint.types = {{"name", CsvType::kBigint}};
    const auto misfit = Read(Bytes("plain.csv"), bigint, 4, 4);
    CHECK(misfit.error.find("line 2, column name: 'ada lovelace' is not a BIGINT") != std::string::npos);
    CsvOptions narrow;
    narrow.max_line_size = 30;
    const auto too_long = Read("a,b\n1,2\n\"" + std::string(40, 'x') + "\",3\n", narrow, 4, 4);
    CHECK(too_long.error.find("line 3 is longer than 30 bytes") != std::string::npos);
  }

  // Random messy files, every column text so that the faults decide.
  std::mt19937_64 random(20261229);
  CsvOptions text;
  text.all_varchar = true;
  for (int i = 0; i < 300; ++i) {
    const auto csv = RandomCsv(random);
    if (const char* dump = std::getenv("CSV_SCAN_DUMP"); dump && std::to_string(i) == dump) {
      std::cout << csv;
      return 0;
    }
    EverywhereSame(csv, text, "random " + std::to_string(i));
  }
  return 0;
}
