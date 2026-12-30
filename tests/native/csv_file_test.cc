// SPDX-License-Identifier: MIT
// CsvInput reads files at any offset, notices a file that changed since it was opened, and reads a pipe and gzip in
// order. A read that waits for a silent writer, or for somebody to type, ends when it is stopped.
#include "check.h"
#include "csv/file.h"
#include "file_error.h"
#include "gzip.h"
#include <quixote/error.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#if defined(_WIN32)
#include "win32.h"
#else
#include <fcntl.h>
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

// All that a reader gives, in reads of `step` bytes.
std::string ReadAll(InOrderReader& reader, size_t step = 4096) {
  std::string all;
  for (;;) {
    const size_t old = all.size();
    all.resize(old + step);
    const uint64_t got = reader.Read({all.data() + old, step});
    all.resize(old + got);
    if (got < step) return all;
  }
}

template <class F>
std::string EngineErrorOf(F&& body) {
  try {
    body();
  } catch (const quixote::EngineError& error) {
    return error.what();
  }
  return {};
}

std::string ReadAt(const CsvInput& input, uint64_t offset, size_t size) {
  std::string out(size, '\0');
  input.Read(offset, {out.data(), out.size()});
  return out;
}

// The writer's end of a named pipe. Connect waits until a reader has opened path().
#if defined(_WIN32)
class PipeWriter {
 public:
  PipeWriter(const fs::path& folder, const std::string& name)
      : path_("\\\\.\\pipe\\" + folder.filename().string() + "_" + name),
        pipe_(CreateNamedPipeW(win32::Widen(path_).c_str(), PIPE_ACCESS_OUTBOUND, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096, 4096,
                               0, nullptr)) {
    CHECK(pipe_ != INVALID_HANDLE_VALUE);
  }
  ~PipeWriter() { CloseHandle(pipe_); }
  PipeWriter(const PipeWriter&) = delete;
  PipeWriter& operator=(const PipeWriter&) = delete;
  const std::string& path() const { return path_; }
  void Connect() { CHECK(ConnectNamedPipe(pipe_, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED); }
  void Write(const std::string& bytes) {
    DWORD written = 0;
    CHECK(::WriteFile(pipe_, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size());
  }

 private:
  std::string path_;
  HANDLE pipe_;
};
#else
class PipeWriter {
 public:
  PipeWriter(const fs::path& folder, const std::string& name) : path_((folder / name).string()) {
    CHECK(::mkfifo(path_.c_str(), 0600) == 0);
  }
  ~PipeWriter() {
    if (fd_ >= 0) ::close(fd_);
    ::unlink(path_.c_str());
  }
  PipeWriter(const PipeWriter&) = delete;
  PipeWriter& operator=(const PipeWriter&) = delete;
  const std::string& path() const { return path_; }
  void Connect() { CHECK((fd_ = ::open(path_.c_str(), O_WRONLY | O_CLOEXEC)) >= 0); }
  void Write(const std::string& bytes) {
    for (size_t at = 0; at < bytes.size();) {
      const auto written = ::write(fd_, bytes.data() + at, bytes.size() - at);
      CHECK(written > 0);
      at += static_cast<size_t>(written);
    }
  }

 private:
  std::string path_;
  int fd_ = -1;
};
#endif

// A thread that says why it failed, on Windows too.
template <class F>
std::thread Start(F body) {
  return std::thread([body = std::move(body)] {
#if defined(_WIN32)
    ReportUncaught();
#endif
    body();
  });
}

// What a read gives that is stopped `wait` after it began, while its writer stays silent. Without a stop it never ends.
std::string ReadStopped(InOrderReader& reader, std::chrono::milliseconds wait) {
  std::string got;
  std::thread read = Start([&] { got = ReadAll(reader); });
  std::this_thread::sleep_for(wait);
  reader.Stop();
  read.join();
  CHECK(ReadAll(reader).empty());  // and so does every later read
  return got;
}

void StopTest(const fs::path& folder) {
  using std::chrono::milliseconds;
  const std::string text = "a,b\n1,2\n";
  // The stop comes while the read waits, or at about the time it starts.
  for (int i = 0; i < 100; ++i) {
    PipeWriter writer(folder, "stop" + std::to_string(i));
    std::thread write = Start([&] {
      writer.Connect();
      writer.Write(text);
    });
    const auto input = CsvInput::Open(writer.path());
    write.join();
    CHECK(input->Head(4) == "a,b\n");
    const auto reader = input->Start();
    const auto got = ReadStopped(*reader, milliseconds(i < 2 ? 200 : 0));
    // An early stop may leave bytes in the pipe, but not those that planning read.
    if (i < 2) CHECK(got == text);
    else CHECK(got.size() >= 4 && text.starts_with(got));
  }
  // Gzip that a stop cuts off is not an error.
  {
    PipeWriter writer(folder, "stop_gzip");
    const auto bytes = quixote::test::Gzip(text);
    std::thread write = Start([&] {
      writer.Connect();
      writer.Write(bytes.substr(0, bytes.size() - 4));
    });
    const auto input = CsvInput::Open(writer.path());
    write.join();
    const auto reader = input->Start();
    CHECK(text.starts_with(ReadStopped(*reader, milliseconds(200))));
  }
}

#if defined(_WIN32)
// Lines typed in a console, and a stop while it waits for more. The console is a new one, so that nothing is typed into
// that of whoever runs the test.
void ConsoleTest() {
  FreeConsole();
  CHECK(AllocConsole());
  const HANDLE keys = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
  CHECK(keys != INVALID_HANDLE_VALUE);
  for (const wchar_t c : std::wstring(L"a,b\r1,2\r")) {
    INPUT_RECORD key{};
    key.EventType = KEY_EVENT;
    key.Event.KeyEvent.bKeyDown = TRUE;
    key.Event.KeyEvent.wRepeatCount = 1;
    key.Event.KeyEvent.uChar.UnicodeChar = c;
    if (c == L'\r') key.Event.KeyEvent.wVirtualKeyCode = VK_RETURN;
    DWORD typed = 0;
    CHECK(WriteConsoleInputW(keys, &key, 1, &typed) && typed == 1);
  }
  const auto input = CsvInput::Open("CONIN$");
  CHECK(input->InOrder());
  const auto reader = input->Start();
  const auto got = ReadStopped(*reader, std::chrono::milliseconds(1000));
  std::fprintf(stderr, "the console gave %zu bytes\n", got.size());
  CHECK(got == "a,b\r\n1,2\r\n");
  CloseHandle(keys);
}
#endif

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
#endif

  // A named pipe is read in order, however its writer writes: the bytes that planning read first, then the rest. It can
  // be read only once. Gzip is inflated whatever its name.
  for (const bool gzip : {false, true}) {
    std::string expected = "a,b\n";
    for (int i = 0; i < 50000; ++i) expected += std::to_string(i) + "," + std::to_string(i * 2) + "\n";
    const std::string bytes = gzip ? quixote::test::Gzip(expected) : expected;
    auto pipe = std::make_unique<PipeWriter>(folder, gzip ? "pipe_gzip.csv" : "pipe.csv");
    const std::string path = pipe->path();
    std::thread writer = Start([&] {
      pipe->Connect();
      for (size_t at = 0; at < bytes.size(); at += 7777) pipe->Write(bytes.substr(at, 7777));
      pipe.reset();
    });
    const auto input = CsvInput::Open(path);
    CHECK(input->InOrder());
    CHECK(input->Head(10) == expected.substr(0, 10));
    CHECK(input->Head(100) == expected.substr(0, 100));
    auto reader = input->Start();
    CHECK(ReadAll(*reader, 1000) == expected);
    writer.join();
    input->CheckUnchanged();
    CHECK(EngineErrorOf([&] { input->Start(); }).find("can be read only once") != std::string::npos);
  }
  StopTest(folder);

  // A regular gzip file is read in order too, and opened again for each pass. One that changed is an error.
  {
    const auto gz = folder / "data.bin";
    std::string text = "a,b\n";
    for (int i = 0; i < 20000; ++i) text += std::to_string(i) + ",x\n";
    Write(gz, quixote::test::Gzip(text) + quixote::test::Gzip("1,y\n"));
    const auto input = CsvInput::Open(gz.string());
    CHECK(input->InOrder());
    CHECK(input->Head(4) == "a,b\n");
    CHECK(input->Head(1u << 30) == text + "1,y\n");
    for (int pass = 0; pass < 2; ++pass) {
      auto reader = input->Start();
      CHECK(ReadAll(*reader, 777) == text + "1,y\n");
    }
    input->CheckUnchanged();
    Write(gz, quixote::test::Gzip(text));
    CHECK(Throws([&] { input->CheckUnchanged(); }));
    CHECK(Throws([&] { input->Start(); }));
  }

  // Bytes in memory read as a stream: inflated if they are gzip, with what follows the last member checked.
  {
    const std::string text = "a,b\n1,2\n";
    auto read = [](std::string bytes) {
      auto input = CsvInput::FromStream(std::move(bytes), "s.csv");
      auto reader = input->Start();
      return ReadAll(*reader, 3);
    };
    CHECK(read(text) == text);
    CHECK(read("") == "");
    CHECK(read("\x1f") == "\x1f");
    CHECK(read(quixote::test::Gzip(text) + std::string(5000, '\0')) == text);
    CHECK(read(quixote::test::Gzip(text) + quixote::test::Gzip("") + quixote::test::Gzip("3,4\n")) == text + "3,4\n");
    CHECK(EngineErrorOf([&] { read(quixote::test::Gzip(text) + "\x1f"); }).find("neither zeros") != std::string::npos);
    CHECK(EngineErrorOf([&] { read(quixote::test::Gzip(text).substr(0, 12)); }).find("ends inside") != std::string::npos);
    CHECK(EngineErrorOf([&] { read("\x1f\x8b"); }).find("ends inside") != std::string::npos);
  }

  fs::remove_all(folder);
#if defined(_WIN32)
  ConsoleTest();
#endif
  return 0;
}
