// SPDX-License-Identifier: MIT
// CsvInput reads files at any offset, notices a file that changed since it was opened, and reads a pipe whole.
#include "check.h"
#include "csv/file.h"
#include "file_error.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#if !defined(_WIN32)
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace quixote::detail;
using namespace quixote::detail::csv;

namespace {

namespace fs = std::filesystem;

void Write(const fs::path& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

template <class F>
bool Throws(F&& body) {
  try {
    body();
  } catch (const FileError&) {
    return true;
  }
  return false;
}

std::string ReadAt(const CsvInput& input, uint64_t offset, size_t size) {
  std::string out(size, '\0');
  input.Read(offset, {out.data(), out.size()});
  return out;
}

}  // namespace

int main() {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path folder = fs::temp_directory_path() / ("quixote_csv_file_test_" + std::to_string(stamp));
  fs::create_directories(folder);
  const auto file = folder / "data.csv";

  // Reads anywhere, and not past the end.
  Write(file, "a,b\n1,2\n3,4\n");
  {
    const auto input = CsvInput::Open(file.string());
    CHECK(input->size() == 12);
    CHECK(input->path() == file.string());
    CHECK(ReadAt(*input, 4, 4) == "1,2\n");
    CHECK(ReadAt(*input, 0, 12) == "a,b\n1,2\n3,4\n");
    CHECK(Throws([&] { ReadAt(*input, 10, 4); }));
    input->CheckUnchanged();
  }

  // An append, a rewrite in place and a file renamed over the path are changes.
  {
    const auto input = CsvInput::Open(file.string());
    std::ofstream(file, std::ios::binary | std::ios::app) << "5,6\n";
    CHECK(Throws([&] { input->CheckUnchanged(); }));
    CHECK(Throws([&] { ReadAt(*input, 0, 4); }));
  }
  {
    Write(file, "a,b\n1,2\n3,4\n");
    const auto input = CsvInput::Open(file.string());
    const auto other = folder / "other.csv";
    Write(other, "x,y\n7,8\n9,0\n");  // as long as the first
    fs::rename(other, file);
    CHECK(Throws([&] { input->CheckUnchanged(); }));
    // A read opens the path again, and refuses the file that is there now.
    CHECK(Throws([&] { ReadAt(*input, 0, 4); }));
  }
  {
    const auto input = CsvInput::Open(file.string());
    fs::remove(file);
    CHECK(Throws([&] { input->CheckUnchanged(); }));
    CHECK(Throws([&] { ReadAt(*input, 0, 4); }));
  }

  // A missing path and a directory.
  CHECK(Throws([&] { CsvInput::Open((folder / "missing.csv").string()); }));
  CHECK(Throws([&] { CsvInput::Open(folder.string()); }));

#if !defined(_WIN32)
  // A read that cannot open the file says why, and does not call an unchanged file changed.
  {
    Write(file, "a,b\n1,2\n");
    const auto input = CsvInput::Open(file.string());
    struct rlimit before{};
    CHECK(::getrlimit(RLIMIT_NOFILE, &before) == 0);
    struct rlimit none = before;
    none.rlim_cur = 3;  // Standard input, output and error are open, so no descriptor is left.
    CHECK(::setrlimit(RLIMIT_NOFILE, &none) == 0);
    std::string error;
    try {
      ReadAt(*input, 0, 4);
    } catch (const FileError& e) {
      error = e.what();
    }
    CHECK(::setrlimit(RLIMIT_NOFILE, &before) == 0);
    CHECK(!error.empty() && error.find("changed") == std::string::npos);
    CHECK(ReadAt(*input, 0, 4) == "a,b\n");
  }

  // A named pipe is read whole, however its writer writes.
  {
    const auto fifo = folder / "pipe.csv";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    std::string expected = "a,b\n";
    for (int i = 0; i < 50000; ++i) expected += std::to_string(i) + "," + std::to_string(i * 2) + "\n";
    std::thread writer([&] {
      std::ofstream out(fifo, std::ios::binary);
      for (size_t at = 0; at < expected.size(); at += 7777) {
        out << expected.substr(at, 7777);
        out.flush();
      }
    });
    const auto input = CsvInput::Open(fifo.string());
    writer.join();
    CHECK(input->size() == expected.size());
    CHECK(ReadAt(*input, 0, expected.size()) == expected);
    input->CheckUnchanged();
  }
#endif

  fs::remove_all(folder);
  return 0;
}
