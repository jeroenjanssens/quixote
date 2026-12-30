// SPDX-License-Identifier: MIT
// The parallel CSV scan reads the same rows, in order, and the same first error, wherever its chunks start.
#include "check.h"
#include "csv/csv_scan.h"
#include "pipeline.h"
#include "query.h"
#include "runtime_factory.h"
#include "file_error.h"
#include "gzip.h"
#include "scan.h"
#include <quixote/error.h>
#include <quixote/query.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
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
// Text that counts what is read of it after planning, and can start to look changed after some reads.
class CountingInput final : public CsvInput {
 public:
  CountingInput(std::string text, uint64_t change_after = UINT64_MAX)
      : inner_(CsvInput::FromText(std::move(text), "test.csv")), change_after_(change_after) {}
  uint64_t size() const override { return inner_->size(); }
  const std::string& path() const override { return inner_->path(); }
  void Read(uint64_t offset, std::span<char> out) const override {
    inner_->Read(offset, out);
    reads.fetch_add(1);
    bytes.fetch_add(out.size());
  }
  void CheckUnchanged() const override {
    if (reads.load() > change_after_) throw FileError(std::errc::io_error, "CSV file changed since planning", "test.csv");
  }
  mutable std::atomic<uint64_t> reads{0}, bytes{0};

 private:
  std::shared_ptr<CsvInput> inner_;
  uint64_t change_after_;
};

// A query over `input`: every column as text, after an optional filter.
Answer RunQuery(std::shared_ptr<CsvInput> input, const CsvOptions& options, uint64_t chunk, size_t threads,
                std::optional<uint64_t> limit = {}, std::optional<Expr> filter = {}, CountingInput* counting = nullptr) {
  Answer answer;
  try {
    auto scan = MakeCsvScan(std::move(input), options, {.chunk_bytes = chunk});
    if (counting) counting->reads = 0, counting->bytes = 0;
    answer.schema = scan->schema();
    Session session(MakeTestRuntime({threads, 1, uint64_t{1} << 30}), uint64_t{512} << 20);
    auto query = QueryAccess::Make(session, std::make_shared<Input>(scan));
    if (filter) query = query.Filter(*filter);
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

bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

// Where the text comes from: memory read at any offset, or bytes read in order, as from a pipe, as they are or in gzip.
enum class Source { kText, kInOrder, kGzip };

std::shared_ptr<CsvInput> InputOf(const std::string& text, Source source) {
  switch (source) {
    case Source::kText: return CsvInput::FromText(text, "test.csv");
    case Source::kInOrder: return CsvInput::FromStream(text, "test.csv");
    case Source::kGzip: return CsvInput::FromStream(quixote::test::Gzip(text), "test.csv");
  }
  return nullptr;
}

// With `stream`, the rows come from a stream, whose caller may stop early, and a count counts the rows of a constant.
Answer Read(const std::string& text, const CsvOptions& options, uint64_t chunk, size_t threads,
            std::optional<uint64_t> limit = {}, bool count = false, bool stream = false, Source source = Source::kText) {
  if (std::getenv("CSV_SCAN_TRACE"))
    std::cerr << "read chunk " << chunk << " threads " << threads << " limit " << (limit ? *limit : -1) << " count "
              << count << " source " << static_cast<int>(source) << " of " << text.size() << " bytes\n";
  Answer answer;
  try {
    auto scan = MakeCsvScan(InputOf(text, source), options, {.chunk_bytes = chunk});
    answer.schema = scan->schema();
    Session session(MakeTestRuntime({threads, 1, uint64_t{1} << 30}), uint64_t{512} << 20);
    auto query = QueryAccess::Make(session, std::make_shared<Input>(scan));
    if (count && stream) {
      auto rows = query.Select({Lit(int64_t{1}).Alias("one")}).Stream();
      uint64_t n = 0;
      while (auto batch = rows.Next()) n += batch->num_rows();
      answer.rows = {std::to_string(n)};
      return answer;
    }
    if (count) {
      const auto table = query.GroupBy({}, {CountRows().Alias("n")}).Select({Col("n").Cast(Type::Utf8)}).Collect();
      answer.rows = Text(table);
      return answer;
    }
    std::vector<Expr> cast;
    for (const auto& field : scan->schema().fields) cast.push_back(Col(field.name).Cast(Type::Utf8).Alias(field.name));
    query = query.Select(cast);
    if (limit) query = query.Limit(*limit);
    if (stream) {
      std::vector<Batch> batches;
      auto rows = query.Stream();
      while (auto batch = rows.Next()) batches.push_back(std::move(*batch));
      answer.rows = Text(Table::FromBatches(query.schema(), std::move(batches)));
    } else {
      answer.rows = Text(query.Collect());
    }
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

// Names what runs next. CTest shows it for a test that fails or runs out of time.
void Running(const std::string& what) { std::cerr << what << std::endl; }

// Every chunk size from 1 byte up, with one and with four threads, gives the answer of one chunk.
void EverywhereSame(const std::string& text, const CsvOptions& options, const std::string& what) {
  Running(what);
  const auto want = Read(text, options, uint64_t{1} << 40, 1);
  const auto want_count = Read(text, options, uint64_t{1} << 40, 1, {}, true);
  if (want.error.empty()) CHECK(want_count.rows == std::vector<std::string>{std::to_string(want.rows.size())});
  for (uint64_t chunk : {1, 2, 3, 5, 7, 11, 16, 31, 64}) {
    for (size_t threads : {1, 4}) {
      Same(Read(text, options, chunk, threads), want, what + " chunk " + std::to_string(chunk) + " threads " +
                                                          std::to_string(threads));
      // count(*) converts no column, so it meets only structural errors (docs/design/csv.md).
      Same(Read(text, options, chunk, threads, {}, true), want_count, what + " count chunk " + std::to_string(chunk));
      // A stream, whose caller may stop early, is served a little at a time.
      Same(Read(text, options, chunk, threads, {}, false, true), want, what + " stream chunk " + std::to_string(chunk));
      Same(Read(text, options, chunk, threads, {}, true, true), want_count, what + " streamed count chunk " + std::to_string(chunk));
      // Input read in order, as it is and in gzip, as a pipe gives it.
      for (const Source source : {Source::kInOrder, Source::kGzip}) {
        const std::string from = source == Source::kGzip ? " gzip" : " in order";
        Same(Read(text, options, chunk, threads, {}, false, false, source), want,
             what + from + " chunk " + std::to_string(chunk) + " threads " + std::to_string(threads));
        Same(Read(text, options, chunk, threads, {}, true, false, source), want_count,
             what + from + " count chunk " + std::to_string(chunk));
        Same(Read(text, options, chunk, threads, {}, false, true, source), want,
             what + from + " stream chunk " + std::to_string(chunk));
      }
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
      Same(Read(text, options, chunk, 4, limit, false, false, Source::kInOrder), expected,
           what + " in order limit " + std::to_string(limit));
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

// Cases with a text of their own.
void NamedCases() {
  // A stream of a constant converts no column: it counts rows. A row that goes on through later chunks still arrives,
  // also for a caller who may stop early, which a scan serves a little at a time.
  {
    Running("stream of a constant");
    std::string text = "a,b\n1,x\n2,\"";
    for (int i = 0; i < 40; ++i) text += "line " + std::to_string(i) + "\n";
    text += "\"\n3,y\n4,\"" + std::string(300, 'z') + "\n\"\n5,w\n";
    for (const uint64_t chunk : {16, 32, 64}) {
      for (const size_t threads : {1, 4}) {
        auto scan = MakeCsvScan(CsvInput::FromText(text, "test.csv"), {}, {.chunk_bytes = chunk});
        Session session(MakeTestRuntime({threads, 1, uint64_t{1} << 30}), uint64_t{512} << 20);
        auto stream = QueryAccess::Make(session, std::make_shared<Input>(scan)).Select({Lit(int64_t{1}).Alias("one")}).Stream();
        uint64_t rows = 0;
        while (auto batch = stream.Next()) rows += batch->num_rows();
        CHECK(rows == 5);
      }
    }
  }

  // A row far longer than a chunk and than the first step of reading it again, from input read at any offset and in
  // order: each gathers it whole.
  {
    Running("long row");
    std::string text = "a,b\n1,x\n2,\"";
    for (int i = 0; i < 30000; ++i) text += "line " + std::to_string(i) + "\n";
    text += "\"\n3,y\n";
    const auto want = Read(text, {}, uint64_t{1} << 40, 1);
    CHECK(want.error.empty() && want.rows.size() == 3);
    for (const Source source : {Source::kText, Source::kInOrder, Source::kGzip})
      for (const uint64_t chunk : {1000, 70000})
        Same(Read(text, {}, chunk, 4, {}, false, false, source), want, "long row chunk " + std::to_string(chunk));
    // With no bound on a row, which a C++ caller may give.
    CsvOptions unbounded;
    unbounded.max_line_size = std::numeric_limits<uint64_t>::max();
    for (const Source source : {Source::kText, Source::kInOrder})
      Same(Read(text, unbounded, 1000, 4, {}, false, false, source), want, "unbounded long row");
  }

  // A line over many chunks is read by the chunk that it starts in. The others do not each look for its end. They are
  // empty, whatever comes before and after them: short rows, another long line, a long quoted field, or the end.
  {
    Running("lines longer than many chunks");
    constexpr uint64_t chunk = uint64_t{64} << 10;
    const std::string filler(size_t{3} << 20, 'y');
    std::string few;
    for (int i = 0; i < 1000; ++i) few += "1,x\n";
    const std::vector<std::string> bodies{
        few + "2," + filler + "\n" + few,        "2," + filler + "\n3," + filler + "\n4,z\n", few + "2," + filler,
        few + "2,\"" + filler + "\"\n" + few,    few + "2,\"a\n" + filler + "\nb\"\n" + few,   "2," + filler + "\r\n3,z\r\n"};
    for (const auto& body : bodies) {
      const std::string text = "a,b\n" + body;
      auto input = std::make_shared<CountingInput>(text);
      const auto got = RunQuery(input, {.header = true}, chunk, 4, {}, {}, input.get());
      const auto want = Read(text, {.header = true}, uint64_t{64} << 20, 1);
      CHECK(got.error.empty() && want.error.empty() && got.rows == want.rows);
      if (input->bytes > 8 * text.size()) std::cerr << input->bytes << " bytes read of " << text.size() << '\n';
      CHECK(input->bytes <= 8 * text.size());
      const auto count = Read(text, {.header = true}, chunk, 4, {}, true);
      CHECK(count.rows == std::vector<std::string>{std::to_string(want.rows.size())});
    }
    // The errors, and their lines, are those of one chunk also after such a line.
    for (const std::string end : {"5,\"open\n", "5,\"a\"b\n", "5,6,7\n", "5,\xff\n"})
      for (const auto& body : bodies) {
        if (body.back() != '\n') continue;
        const std::string text = "a,b\n" + body + end;
        const auto want = Read(text, {.header = true, .sample_bytes = 1000}, uint64_t{64} << 20, 1);
        const auto got = Read(text, {.header = true, .sample_bytes = 1000}, chunk, 4);
        CHECK(!want.error.empty() && got.error == want.error);
      }
    const std::string text = "a,b\n" + bodies[0];
    const auto want = Read(text, {.header = true, .max_line_size = 1 << 20}, uint64_t{64} << 20, 1);
    CHECK(Contains(want.error, "line 1002 is longer than"));
    CHECK(Read(text, {.header = true, .max_line_size = 1 << 20}, chunk, 4).error == want.error);
  }

  // Errors name the line, in file order, for every chunk size.
  {
    Running("errors with their lines");
    const auto unterminated = Read(Bytes("unterminated.csv"), {}, 3, 4);
    CHECK(unterminated.error.find("the quote that opens on line 3 is never closed") != std::string::npos);
    const auto utf8 = Read(Bytes("invalid_utf8.csv"), {}, 3, 4);
    CHECK(utf8.error.find("line 3: invalid UTF-8") != std::string::npos);
    // One bad byte among rows of ASCII: in a row at the start, the middle or the end, with a last line break or not.
    for (const size_t bad : {size_t{0}, size_t{700}, size_t{1499}})
      for (const bool ends : {true, false})
        for (const uint64_t chunk : {uint64_t{64}, uint64_t{4096}, uint64_t{0}})
          for (const auto source : {Source::kText, Source::kInOrder}) {
            std::string text = "a,b\n";
            for (size_t r = 0; r < 1500; ++r) text += r == bad ? "abc,d\xffg\n" : "abc,defg\n";
            if (!ends) text.pop_back();
            const auto answer = Read(text, {.header = true}, chunk, 4, {}, false, false, source);
            CHECK(Contains(answer.error, "line " + std::to_string(bad + 2) + ": invalid UTF-8"));
          }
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

  // A fault whose line is in a chunk that another context has finished and given back: the quote that never closes
  // opens on line 2, in the middle of a row that runs over many chunks.
  EverywhereSame("a,b,c\n1,\"x\ny\nz\",\"p\nq\nr\n", {}, "quote in a given-back chunk");
  CHECK(Contains(Read("a,b,c\n1,\"x\ny\nz\",\"p\nq\nr\n", {}, 2, 4).error, "the quote that opens on line 4"));
  // A value that does not fit comes before a row with too many fields, in one chunk and in many.
  {
    Running("misfit");
    CsvOptions bigint;
    bigint.types = {{"a", CsvType::kBigint}};
    const std::string csv = "a,b\n1,x\nzz,y\n3,z\n4,w,extra\n";
    EverywhereSame(csv, bigint, "misfit before a long row");
    for (int i = 0; i < 50; ++i)
      CHECK(Contains(Read(csv, bigint, 1 << 20, 4).error, "line 3, column a: 'zz' is not a BIGINT"));
  }

  // A filter skips a value that does not fit in a column it does not need.
  {
    Running("filter over a misfit");
    CsvOptions bigint;
    bigint.types = {{"b", CsvType::kBigint}};
    const std::string csv = "a,b\n1,oops\n7,70\n9,90\n";
    for (uint64_t chunk : {3, 1 << 20}) {
      const auto answer =
          RunQuery(CsvInput::FromText(csv, "test.csv"), bigint, chunk, 4, {}, Col("a").Greater(Lit(int64_t{5})));
      if (!answer.error.empty()) std::cerr << "filtered: " << answer.error << "\n";
      CHECK(answer.error.empty());
      CHECK(answer.rows == (std::vector<std::string>{"7|70", "9|90"}));
      const auto all =
          RunQuery(CsvInput::FromText(csv, "test.csv"), bigint, chunk, 4, {}, Col("a").Greater(Lit(int64_t{0})));
      CHECK(Contains(all.error, "line 2, column b: 'oops' is not a BIGINT"));
      // With a limit that the bad row would meet, the answer is the error, never a row with NULL in its place.
      for (size_t threads : {1, 4}) {
        const auto first =
            RunQuery(CsvInput::FromText(csv, "test.csv"), bigint, chunk, threads, 1, Col("a").Greater(Lit(int64_t{0})));
        CHECK(first.rows.empty());
        CHECK(Contains(first.error, "line 2, column b: 'oops' is not a BIGINT"));
      }
    }
  }

  // LIMIT 1 over many chunks reads about one chunk, however many contexts start at once.
  {
    Running("LIMIT 1");
    std::string csv = "a,b\n";
    for (int i = 0; i < 20000; ++i) csv += std::to_string(i) + ",x\n";
    for (int round = 0; round < 20; ++round) {
      auto input = std::make_shared<CountingInput>(csv);
      const auto answer = RunQuery(input, {}, 4096, 4, 1, {}, input.get());
      CHECK(answer.rows.size() == 1);
      if (input->reads > 2) std::cerr << "LIMIT 1 made " << input->reads << " reads\n";
      CHECK(input->reads <= 2);
    }
  }

  // A line without an end is read only as far as max_line_size needs, by every context.
  {
    Running("line without an end");
    CsvOptions narrow;
    narrow.max_line_size = 1000;
    const std::string csv = "a,b\n1,2\n" + std::string(4 << 20, 'x');
    auto input = std::make_shared<CountingInput>(csv);
    const auto answer = RunQuery(input, narrow, 4096, 4, {}, {}, input.get());
    CHECK(Contains(answer.error, "line 3 is longer than 1000 bytes"));
    if (input->bytes > (4u << 20)) std::cerr << "read " << input->bytes << " bytes of a long line\n";
    CHECK(input->bytes <= (4u << 20));
  }

  // A file that changes while the query runs fails it.
  {
    Running("changed file");
    std::string csv = "a,b\n";
    for (int i = 0; i < 5000; ++i) csv += std::to_string(i) + ",x\n";
    auto input = std::make_shared<CountingInput>(csv, 3);
    const auto answer = RunQuery(input, {}, 1024, 4, {}, {}, nullptr);
    CHECK(Contains(answer.error, "CSV file changed since planning"));
  }
}

// The program runs whole, or as one of kParts parts that CTest runs side by side: each takes every kParts-th file.
constexpr int kParts = 8;

}  // namespace

int main(int argc, char** argv) {
  CHECK(argc >= 2 && argc <= 4);
  folder = argv[1];
  const int part = argc == 3 ? std::atoi(argv[2]) : -1;
  CHECK(part < kParts);
  const auto mine = [part](size_t i) { return part < 0 || i % kParts == static_cast<size_t>(part); };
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
  if (mine(0)) {
    Running("rows of plain.csv");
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
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(folder))
    if (entry.path().extension() == ".csv") names.push_back(entry.path().filename().string());
  std::sort(names.begin(), names.end());  // the same order in every part
  for (size_t i = 0; i < names.size(); ++i) {
    const auto& name = names[i];
    if (!mine(i)) continue;
    if (name == "empty.csv" || name.starts_with("utf16")) continue;  // fail while sniffing
    if (const char* only = std::getenv("CSV_SCAN_ONLY"); only && name != only) continue;
    EverywhereSame(Bytes(name), {}, name);
  }

  if (mine(0)) NamedCases();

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
    if (mine(i)) EverywhereSame(csv, text, "random " + std::to_string(i));
  }
  return 0;
}
