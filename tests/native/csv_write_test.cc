// SPDX-License-Identifier: MIT
// What a program sees of WriteCsv: the bytes, the order of the rows, files that appear only when the query has
// succeeded, files of the application, and errors.

#include "check.h"
#include "runtime_factory.h"
#include <quixote/csv.h>
#include <quixote/error.h>
#include <quixote/file.h>
#include <quixote/query.h>
#include <quixote/sql.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

using namespace quixote;

namespace {

std::filesystem::path folder;

std::string Contents(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

size_t Entries() { return static_cast<size_t>(std::distance(std::filesystem::directory_iterator(folder), {})); }

std::string ErrorOf(const std::function<void()>& run, ErrorCode* code = nullptr) {
  try {
    run();
  } catch (const EngineError& error) {
    if (code) *code = error.code();
    return error.what();
  }
  return {};
}

bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

// A file of the application that keeps what it gets, and can fail on a write.
class Recorder final : public OutputFile {
 public:
  explicit Recorder(int fail_on = -1) : fail_on_(fail_on) {}
  void Write(std::span<const std::byte> bytes, const CancelToken&) override {
    std::lock_guard lock(mutex_);
    if (writes++ == fail_on_) throw std::runtime_error("the disk is full");
    text.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  }
  void Finish(const CancelToken&) override { ++finished; }
  void Abandon() noexcept override { ++abandoned; }
  std::string text;
  int writes = 0;
  std::atomic<int> finished{0}, abandoned{0};

 private:
  std::mutex mutex_;
  int fail_on_;
};

}  // namespace

int main() {
  folder = std::filesystem::temp_directory_path() /
           ("quixote_csv_write_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(folder);
  Session session(MakeTestRuntime({8, 1, uint64_t{1} << 30}), uint64_t{256} << 20);
  const auto out = folder / "out.csv";

  // The bytes: a header, quotes only where they are needed, NULL as nothing and an empty text as "".
  {
    WriteCsv(session.Sql("SELECT 1 AS a, 'x,y' AS b, NULL::VARCHAR AS c, '' AS d, 'say \"hi\"' AS e, ' s' AS f, "
                         "2.5::DOUBLE AS g, DATE '2024-02-29' AS h, false AS i"),
             out.string());
    CHECK(Contents(out) == "a,b,c,d,e,f,g,h,i\n1,\"x,y\",,\"\",\"say \"\"hi\"\"\",\" s\",2.5,2024-02-29,false\n");
    CHECK(Entries() == 1);
  }

  // Without a header and with a tab. A comma needs no quotes then, and a tab does.
  {
    CsvWriteOptions options;
    options.header = false;
    options.delim = '\t';
    options.overwrite = true;
    WriteCsv(session.Sql("SELECT 'x,y' AS a, 'p' || chr(9) || 'q' AS b"), out.string(), options);
    CHECK(Contents(out) == "x,y\t\"p\tq\"\n");
  }

  // A file that is there stays unless the write may overwrite it.
  {
    ErrorCode code{};
    const auto error = ErrorOf([&] { WriteCsv(session.Sql("SELECT 2 AS a"), out.string()); }, &code);
    CHECK(code == ErrorCode::IO && Contains(error, "out.csv"));
    CHECK(Contents(out) == "x,y\t\"p\tq\"\n" && Entries() == 1);
  }

  // A result without rows has its header.
  {
    WriteCsv(session.Sql("SELECT 1 AS a, 'x' AS b WHERE false"), out.string(), {.overwrite = true});
    CHECK(Contents(out) == "a,b\n");
  }

  // Numbers are written as a cast to text writes them, whichever way that takes, and text of every length next to them.
  {
    const std::vector<std::string> numbers{
        "(i * 7919 % 200003 - 100000) / 100.0::DOUBLE", "(i * 7919 % 2000003) / 1000000.0::DOUBLE", "i * 59.83::DOUBLE",
        "sqrt(i::DOUBLE)", "(i - 500) * 1e7::DOUBLE", "1.0::DOUBLE / (i + 1)", "i * 1e-7::DOUBLE", "(i * 7919 % 1999 - 999) / 8.0::DOUBLE",
        "i * i * i * 922337::BIGINT * (1 - 2 * (i % 2))", "(i % 256)::UTINYINT", "(i % 256 - 128)::TINYINT", "(i * 65537)::INTEGER"};
    for (const auto& number : numbers) {
      WriteCsv(session.Sql("SELECT v, v::VARCHAR AS t FROM (SELECT " + number + " AS v FROM range(20000) r(i))"), out.string(),
               {.header = false, .overwrite = true});
      std::ifstream input(out, std::ios::binary);
      size_t lines = 0;
      for (std::string line; std::getline(input, line); ++lines) {
        const auto comma = line.find(',');
        if (line.substr(0, comma) != line.substr(comma + 1)) std::fprintf(stderr, "%s: %s\n", number.c_str(), line.c_str());
        CHECK(line.substr(0, comma) == line.substr(comma + 1));
      }
      CHECK(lines == 20000);
    }
    std::string want;
    for (size_t size = 1; size <= 40; ++size)
      for (size_t at = 0; at < size; ++at) want += std::string(at, 'a') + "~" + std::string(size - at - 1, 'b') + "\n";
    const std::string plain = "SELECT repeat('a', at) || '~' || repeat('b', n - at - 1) AS s FROM (SELECT x.range AS n, y.range AS at "
                              "FROM range(1, 41) x, range(40) y WHERE y.range < x.range) ORDER BY n, at";
    WriteCsv(session.Sql(plain), out.string(), {.header = false, .overwrite = true});
    CHECK(Contents(out) == want);
    // With each byte that needs quotes, at every place of a text of every length.
    for (const std::string special : {",", "\"", "\n", "\r"}) {
      const std::string sql = "SELECT replace(s, '~', '" + special + "') AS s FROM (" + plain + ")";
      std::string quoted;
      for (const char c : want) quoted += c == '~' ? (special == "\"" ? "\"\"" : special) : c == '\n' ? "\"\n\"" : std::string(1, c);
      quoted = "\"" + quoted.substr(0, quoted.size() - 1);
      WriteCsv(session.Sql(sql), out.string(), {.header = false, .overwrite = true});
      CHECK(Contents(out) == quoted);
    }
  }

  // Many batches on 8 threads are written in the order of the query.
  {
    WriteCsv(session.Sql("SELECT range AS i, range * 2 AS j FROM range(300000) ORDER BY i DESC"), out.string(),
             {.overwrite = true});
    std::string want = "i,j\n";
    for (int64_t i = 299999; i >= 0; --i) want += std::to_string(i) + "," + std::to_string(2 * i) + "\n";
    CHECK(Contents(out) == want);
  }
  // With as little memory as collecting the rows needs: the text of a batch is formatted in slices.
  for (int run = 0; run < 5; ++run) {
    ExecutionOptions execution;
    execution.memory_limit = uint64_t{4} << 20;
    const auto query = session.Sql("SELECT range AS i FROM range(300000)");
    CHECK(query.Collect(execution).num_rows() == 300000);
    WriteCsv(query, out.string(), {.overwrite = true}, execution);
    std::string want = "i\n";
    for (int64_t i = 0; i < 300000; ++i) want += std::to_string(i) + "\n";
    CHECK(Contents(out) == want);
  }

  // A slice is bounded by the text of its own rows. Short rows after long ones, and long ones after short ones, fit
  // in little memory, and a few long values do not make the writes after them small.
  {
    // Rows of 100 KB from the first one on, then short rows, then long ones again.
    const std::string sql =
        "SELECT range AS i, CASE WHEN range < 20 OR range >= 200000 THEN repeat('x', 100000) ELSE 'y' END AS s "
        "FROM range(200020)";
    std::string want = "i,s\n";
    for (int64_t i = 0; i < 200020; ++i)
      want += std::to_string(i) + "," + ((i < 20 || i >= 200000) ? std::string(100000, 'x') : "y") + "\n";
    for (int run = 0; run < 3; ++run) {
      ExecutionOptions execution;
      execution.memory_limit = uint64_t{16} << 20;
      auto file = std::make_shared<Recorder>();
      WriteCsv(session.Sql(sql), file, {}, execution);
      CHECK(file->text == want && file->finished == 1);
      // About 4 MB of text and 2 MB of short rows. Slices of up to 256 KiB would take about 24 writes; the long
      // values make some smaller, but the short rows after them are not written one or a few at a time.
      CHECK(file->writes < 400);
    }
  }

  // BLOBs are written as a cast to text writes them, and quoted where they hold the delimiter.
  {
    auto file = std::make_shared<Recorder>();
    WriteCsv(session.Sql("SELECT '\\xFF\\x00'::BLOB AS b, 'a b'::BLOB AS c, ''::BLOB AS d"), file, {.delim = ' '});
    CHECK(file->text == "b c d\n\\xFF\\x00 \"a b\" \"\"\n");
  }

  // A LIMIT stops the query, and the file has the rows that it keeps.
  {
    WriteCsv(session.Sql("SELECT range AS i FROM range(100000000) LIMIT 3"), out.string(), {.overwrite = true});
    CHECK(Contents(out) == "i\n0\n1\n2\n");
  }

  // A query that fails leaves no file, and nothing beside it.
  {
    const auto failed = folder / "failed.csv";
    ErrorCode code{};
    const auto error = ErrorOf([&] {
      WriteCsv(session.Sql("SELECT range AS i, 10 % (range - 200000) AS q FROM range(300000)"), failed.string());
    }, &code);
    CHECK(!error.empty() && !std::filesystem::exists(failed) && Entries() == 1);
  }

  // A column that CSV cannot hold fails before a file is made.
  {
    ErrorCode code{};
    const auto error = ErrorOf([&] { WriteCsv(session.Sql("SELECT [1, 2] AS l"), (folder / "list.csv").string()); }, &code);
    CHECK(code == ErrorCode::NotImplemented && Contains(error, "column 'l'") && Entries() == 1);
    CHECK(Contains(ErrorOf([&] { WriteCsv(session.Sql("SELECT 1 AS a"), out.string(), {.delim = '"', .overwrite = true}); }),
                   "delimiter '\"'"));
  }

  // A file of the application gets the bytes in order and one Finish.
  {
    auto file = std::make_shared<Recorder>();
    WriteCsv(session.Sql("SELECT range AS i FROM range(100000)"), file);
    std::string want = "i\n";
    for (int i = 0; i < 100000; ++i) want += std::to_string(i) + "\n";
    CHECK(file->text == want && file->finished == 1 && file->abandoned == 0);
  }

  // One whose write fails is abandoned, and the caller gets its exception.
  {
    auto file = std::make_shared<Recorder>(1);
    bool got = false;
    try {
      WriteCsv(session.Sql("SELECT range AS i FROM range(1000000)"), file);
    } catch (const std::runtime_error& error) {
      got = Contains(error.what(), "the disk is full");
    }
    CHECK(got && file->finished == 0 && file->abandoned == 1);
  }

  // So is one for a query that fails, and one with overwrite, which is only for a path.
  {
    auto file = std::make_shared<Recorder>();
    CHECK(!ErrorOf([&] { WriteCsv(session.Sql("SELECT 1 % 0 AS q"), file); }).empty());
    CHECK(file->finished == 0 && file->abandoned == 1);
    auto other = std::make_shared<Recorder>();
    CHECK(Contains(ErrorOf([&] { WriteCsv(session.Sql("SELECT 1 AS a"), other, {.overwrite = true}); }), "overwrite"));
    CHECK(other->finished == 0 && other->abandoned == 1 && other->text.empty());
  }

  std::filesystem::remove_all(folder);
  return 0;
}
