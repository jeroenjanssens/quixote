// SPDX-License-Identifier: MIT
// What a program sees of include/quixote/csv.h: ScanCsv's options, several files, and its errors.

#include "batch.h"
#include "check.h"
#include "runtime_factory.h"
#include <quixote/csv.h>
#include <quixote/error.h>
#include <quixote/query.h>
#include <algorithm>
#include <chrono>
#include <functional>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif

using namespace quixote;

namespace {

std::filesystem::path folder;

std::string Write(const std::string& name, const std::string& text) {
  const auto path = folder / name;
  std::ofstream(path, std::ios::binary) << text;
  return path.string();
}

// Every row as its values cast to text, joined by '|', NULL as "∅".
std::vector<std::string> Rows(const Query& query) {
  std::vector<Expr> text;
  for (const auto& field : query.schema().fields) text.push_back(Col(field.name).Cast(Type::Utf8).Alias(field.name));
  std::vector<std::string> rows;
  const auto table = query.Select(text).Collect();
  for (const auto& batch : table.batches()) {
    const auto columns = detail::Columns(batch);
    for (uint64_t r = 0; r < batch.num_rows(); ++r) {
      std::string row;
      for (size_t c = 0; c < columns.size(); ++c) {
        const auto& column = columns[c];
        const uint64_t i = column.offset + r;
        if (c) row += '|';
        if (column.validity.size() && !((std::to_integer<unsigned>(column.validity.data()[i / 8]) >> (i % 8)) & 1)) {
          row += "∅";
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

std::string ErrorOf(const std::function<void()>& run) {
  try {
    run();
  } catch (const EngineError& error) {
    return error.what();
  }
  return {};
}

bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

}  // namespace

int main() {
  folder = std::filesystem::temp_directory_path() /
           ("quixote_csv_api_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(folder);
  Session session(MakeTestRuntime({4, 1, uint64_t{1} << 30}), uint64_t{256} << 20);

  // Sniffed: names, types and rows.
  const auto people = Write("people.csv", "id,name,score\n1,Ann,12.5\n2,\"Bo, Jr.\",\n3,NA,7\n");
  {
    const auto query = ScanCsv(session, people);
    const auto& fields = query.schema().fields;
    CHECK(fields.size() == 3 && fields[0].name == "id" && fields[1].name == "name" && fields[2].name == "score");
    CHECK(fields[0].type == Type::Int64 && fields[1].type == Type::Utf8 && fields[2].type == Type::Float64);
    CHECK(Rows(query) == (std::vector<std::string>{"1|Ann|12.5", "2|Bo, Jr.|∅", "3|NA|7.0"}));
  }

  // Each option wins over the sniffer.
  {
    CsvReadOptions options;
    options.header = false;
    options.all_varchar = true;
    const auto query = ScanCsv(session, people, options);
    CHECK(query.schema().fields[0].name == "column0" && query.schema().fields[2].type == Type::Utf8);
    CHECK(Rows(query).front() == "id|name|score");
  }
  {
    CsvReadOptions options;
    options.types = {{"id", Type::Utf8}, {"score", Type::Decimal128(38, 0)}};
    options.nullstr = std::vector<std::string>{"NA"};
    const auto error = ErrorOf([&] { Rows(ScanCsv(session, people, options)); });
    CHECK(Contains(error, "line 2, column score: '12.5' is not a DECIMAL"));
    options.types = {{"id", Type::Utf8}};
    const auto rows = Rows(ScanCsv(session, people, options));
    CHECK(rows == (std::vector<std::string>{"1|Ann|12.5", "2|Bo, Jr.|∅", "3|∅|7.0"}));
  }
  {
    const auto semis = Write("semis.txt", "a;b\n1;x\n# skip;me\n2;y\n");
    CsvReadOptions options;
    options.delim = ';';
    options.comment = '#';
    CHECK(Rows(ScanCsv(session, semis, options)) == (std::vector<std::string>{"1|x", "2|y"}));
  }
  {
    const auto latin = Write("latin.csv", "name\ncaf\xe9\n");
    CHECK(Contains(ErrorOf([&] { Rows(ScanCsv(session, latin)); }), "UTF-8"));
    CsvReadOptions options;
    options.encoding = "latin-1";
    options.header = true;
    CHECK(Rows(ScanCsv(session, latin, options)) == (std::vector<std::string>{"caf\xc3\xa9"}));
  }

  // Options that cannot be.
  {
    CsvReadOptions options;
    options.types = {{"id", Type::Int32}};
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, people, options); }), "cannot read column 'id' as"));
    options = {};
    options.encoding = "utf-16";
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, people, options); }), "encoding is 'utf-8' or 'latin-1'"));
    options = {};
    options.sample_size = 0;
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, people, options); }), "sample_size"));
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, (folder / "missing.csv").string()); }), "missing.csv"));
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, std::vector<std::string>{}); }), "at least one path"));
  }

  // A sample of the whole file sees the text in the last row.
  {
    std::string late = "n\n";
    for (int i = 0; i < 50; ++i) late += std::to_string(i) + "\n";
    late += "many\n";
    const auto path = Write("late.csv", late);
    CsvReadOptions options;
    options.sample_size = 10;
    CHECK(Contains(ErrorOf([&] { Rows(ScanCsv(session, path, options)); }), "'many' is not a BIGINT"));
    options.sample_size = -1;
    CHECK(ScanCsv(session, path, options).schema().fields[0].type == Type::Utf8);
  }

  // Several files: their rows, in common types.
  {
    const auto a = Write("a.csv", "k,v\n1,10\n2,20\n");
    const auto b = Write("b.csv", "k,v\n3,2.5\n");
    const auto c = Write("c.csv", "k,v\n4,x\n");
    const auto two = ScanCsv(session, std::vector<std::string>{a, b});
    CHECK(two.schema().fields[1].type == Type::Float64);
    // File after file, in the order given.
    CHECK(Rows(two) == (std::vector<std::string>{"1|10.0", "2|20.0", "3|2.5"}));
    const auto three = ScanCsv(session, std::vector<std::string>{a, b, c});
    CHECK(three.schema().fields[0].type == Type::Int64 && three.schema().fields[1].type == Type::Utf8);
    CHECK(Rows(three).size() == 4);
    // A file without values, or without a value in a column, leaves the type to the others.
    const auto none = Write("none.csv", "k,v\n");
    const auto empty = Write("empty_v.csv", "k,v\n5,\n6,NA\n");
    const auto quiet = ScanCsv(session, std::vector<std::string>{a, none, empty});
    CHECK(quiet.schema().fields[0].type == Type::Int64 && quiet.schema().fields[1].type == Type::Int64);
    CHECK(Rows(quiet) == (std::vector<std::string>{"1|10", "2|20", "5|∅", "6|∅"}));
    // A double does not hold this integer exactly, so the column is text, with both values as written.
    const auto exact = Write("exact.csv", "k,v\n7,9007199254740993\n");
    const auto mixed = ScanCsv(session, std::vector<std::string>{exact, b});
    CHECK(mixed.schema().fields[1].type == Type::Utf8);
    CHECK(Rows(mixed) == (std::vector<std::string>{"7|9007199254740993", "3|2.5"}));
    // A type given wins in every file.
    CsvReadOptions given;
    given.types = {{"v", Type::Float64}};
    CHECK(ScanCsv(session, std::vector<std::string>{a, c}, given).schema().fields[1].type == Type::Float64);
    const auto other = Write("other.csv", "k,w\n1,2\n");
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, std::vector<std::string>{a, other}); }),
                   "has the columns (k, w), but"));
  }

  // A directory gives its .csv files and a glob its matches, sorted by path, as ScanParquet takes them.
  {
    std::filesystem::create_directory(folder / "parts");
    Write("parts/b.csv", "k\n3\n");
    Write("parts/a.csv", "k\n1\n2\n");
    Write("parts/c.txt", "k\n9\n");
    CHECK(Rows(ScanCsv(session, (folder / "parts").string())) == (std::vector<std::string>{"1", "2", "3"}));
    CHECK(Rows(ScanCsv(session, (folder / "parts" / "*.csv").string())) == (std::vector<std::string>{"1", "2", "3"}));
    CHECK(Rows(ScanCsv(session, std::vector<std::string>{(folder / "parts" / "c.txt").string(),
                                                         (folder / "parts" / "[ab].csv").string()})) ==
          (std::vector<std::string>{"9", "1", "2", "3"}));
  }

  // Broken gzip fails with an error that says so, whatever the encoding: here a header and a block of no valid type.
  {
    const auto gzip = Write("t.csv.gz", std::string("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10) + "\xff\xff\n");
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, gzip); }), "is not valid gzip"));
    CsvReadOptions latin;
    latin.encoding = "latin-1";
    CHECK(Contains(ErrorOf([&] { ScanCsv(session, gzip, latin); }), "is not valid gzip"));
  }

#if !defined(_WIN32)
  // More files than the process may have open: only those being read are open.
  {
    std::vector<std::string> many;
    for (int i = 0; i < 300; ++i) many.push_back(Write("many" + std::to_string(i) + ".csv", "n\n" + std::to_string(i) + "\n"));
    struct rlimit before{};
    CHECK(::getrlimit(RLIMIT_NOFILE, &before) == 0);
    struct rlimit low = before;
    low.rlim_cur = 128;
    CHECK(::setrlimit(RLIMIT_NOFILE, &low) == 0);
    std::string error;
    uint64_t rows = 0;
    try {
      rows = Rows(ScanCsv(session, many)).size();
    } catch (const EngineError& e) {
      error = e.what();
    }
    CHECK(::setrlimit(RLIMIT_NOFILE, &before) == 0);
    CHECK(error.empty());
    CHECK(rows == 300);
  }
#endif

  std::filesystem::remove_all(folder);
  return 0;
}
