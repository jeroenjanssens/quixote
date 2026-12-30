// SPDX-License-Identifier: MIT
// A format that streams, such as CSV, writes a FIFO, a device or a descriptor of the process directly and in order.
// A regular file still appears only when the write is finished.
#include "check.h"
#include "write_file.h"
#include "quixote/error.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <thread>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace quixote;
using namespace quixote::detail;

namespace {
#if !defined(_WIN32)
std::span<const std::byte> Bytes(std::string_view text) { return std::as_bytes(std::span(text.data(), text.size())); }

std::string Contents(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

size_t Entries(const std::filesystem::path& dir) {
  return static_cast<size_t>(std::distance(std::filesystem::directory_iterator(dir), {}));
}

void ARegularFileAppearsWhenFinished(const std::filesystem::path& dir) {
  const auto path = dir / "out.csv";
  auto file = OpenWriteFile(path.string(), false, {}, kCsvFile);
  file->Write(Bytes("a,b\n"));
  CHECK(!std::filesystem::exists(path));
  file->Finish();
  CHECK(Contents(path) == "a,b\n" && Entries(dir) == 1);
  std::filesystem::remove(path);
}

// The FIFO stays one, nothing is left beside it, and its reader gets the bytes in order.
void AFifo(const std::filesystem::path& dir) {
  const auto path = dir / "fifo";
  CHECK(::mkfifo(path.c_str(), 0600) == 0);
  std::string got;
  std::thread reader([&] {
    std::ifstream input(path, std::ios::binary);
    got.assign(std::istreambuf_iterator<char>(input), {});
  });
  {
    auto file = OpenWriteFile(path.string(), false, {}, kCsvFile);
    file->Write(Bytes("a,b\n"));
    file->Write(Bytes("1,2\n"));
    file->Finish();
  }
  reader.join();
  CHECK(got == "a,b\n1,2\n");
  struct stat info;
  CHECK(::lstat(path.c_str(), &info) == 0 && S_ISFIFO(info.st_mode) && Entries(dir) == 1);
  std::filesystem::remove(path);
}

// A descriptor that leads to a regular file goes on at its offset, and one that appends goes on at the end.
void ADescriptor(const std::filesystem::path& dir) {
  const auto path = dir / "log.csv";
  for (const bool append : {false, true}) {
    { std::ofstream(path, std::ios::binary) << "old\n"; }
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC | (append ? O_APPEND : 0));
    CHECK(fd >= 0);
    if (!append) CHECK(::write(fd, "new\n", 4) == 4);
    for (const std::string name : {"/dev/fd/" + std::to_string(fd), "/proc/self/fd/" + std::to_string(fd)}) {
      if (name.starts_with("/proc") && !std::filesystem::exists("/proc/self/fd")) continue;
      auto file = OpenWriteFile(name, false, {}, kCsvFile);
      file->Write(Bytes("a,b\n"));
      file->Finish();
    }
    // The descriptor itself has gone on, too.
    CHECK(::write(fd, "end\n", 4) == 4);
    ::close(fd);
    const std::string twice = std::filesystem::exists("/proc/self/fd") ? "a,b\na,b\n" : "a,b\n";
    CHECK(Contents(path) == (append ? "old\n" : "new\n") + twice + "end\n");
    CHECK(Entries(dir) == 1);
  }
  std::filesystem::remove(path);
}

// /dev/stdout is a descriptor, too, whatever it leads to.
void StandardOutput(const std::filesystem::path& dir) {
  const auto path = dir / "stdout.csv";
  const int saved = ::dup(1);
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  CHECK(saved >= 0 && fd >= 0 && ::dup2(fd, 1) == 1);
  ::close(fd);
  try {
    auto file = OpenWriteFile("/dev/stdout", false, {}, kCsvFile);
    file->Write(Bytes("a,b\n"));
    file->Finish();
  } catch (...) {
    ::dup2(saved, 1);
    throw;
  }
  CHECK(::dup2(saved, 1) == 1);
  ::close(saved);
  CHECK(Contents(path) == "a,b\n" && Entries(dir) == 1);
  std::filesystem::remove(path);
}

// Parquet does not stream: it replaces a FIFO with a file.
void ParquetReplacesAFifo(const std::filesystem::path& dir) {
  const auto path = dir / "fifo";
  CHECK(::mkfifo(path.c_str(), 0600) == 0);
  auto file = OpenWriteFile(path.string(), true);
  file->Write(Bytes("PAR1"));
  file->Finish();
  struct stat info;
  CHECK(::lstat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && Contents(path) == "PAR1");
  std::filesystem::remove(path);
}

// A program that ends without running destructors, as the quixote program does after Ctrl-C, removes the temporary files
// of the outputs it has not published, and publishes none after that. A file that is published stays.
void UnpublishedFilesAreDiscarded(const std::filesystem::path& dir) {
  const auto before = Entries(dir);
  const auto published = dir / "published.csv";
  auto done = OpenWriteFile(published.string(), false, {}, kCsvFile);
  done->Write(Bytes("a\n"));
  done->Finish();
  const auto pending = dir / "pending.csv";
  auto open = OpenWriteFile(pending.string(), false, {}, kCsvFile);
  open->Write(Bytes("b\n"));
  CHECK(Entries(dir) == before + 2);
  DiscardUnpublishedFiles();
  CHECK(Entries(dir) == before + 1 && Contents(published) == "a\n");
  const auto cancelled = [](auto&& call) {
    try { call(); }
    catch (const EngineError& error) { return error.code() == ErrorCode::Cancelled; }
    return false;
  };
  CHECK(cancelled([&] { open->Finish(); }) && !std::filesystem::exists(pending));
  auto later = OpenWriteFile((dir / "later.csv").string(), false, {}, kCsvFile);
  CHECK(cancelled([&] { later->Write(Bytes("c\n")); }) && Entries(dir) == before + 1);
}
#endif
}  // namespace

int main() {
#if !defined(_WIN32)
  char pattern[] = "quixote-stream-XXXXXX";
  CHECK(::mkdtemp(pattern));
  const std::filesystem::path dir = std::filesystem::absolute(pattern);
  struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{dir};
  ARegularFileAppearsWhenFinished(dir);
  AFifo(dir);
  ADescriptor(dir);
  StandardOutput(dir);
  ParquetReplacesAFifo(dir);
  UnpublishedFilesAreDiscarded(dir);  // the last: no file is published after it
#endif
  return 0;
}
