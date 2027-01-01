// SPDX-License-Identifier: MIT
#include "csv/file.h"
#include "csv/zlib_ng_names.h"
#include "file_error.h"
#include "path_text.h"
#include <quixote/error.h>
#include <zlib-ng.h>
#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <functional>
#include <mutex>
#include <new>
#include <utility>
#include <vector>
#if defined(_WIN32)
#include "win32.h"
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace quixote::detail::csv {

namespace {

[[noreturn]] void Changed(const std::string& path) {
  throw FileError(std::errc::io_error, "CSV file changed since planning", path);
}

class TextInput final : public CsvInput {
 public:
  TextInput(std::string text, std::string name) : text_(std::move(text)), name_(std::move(name)) {}
  uint64_t size() const override { return text_.size(); }
  const std::string& path() const override { return name_; }
  void Read(uint64_t offset, std::span<char> out) const override {
    if (offset > text_.size() || out.size() > text_.size() - offset) Changed(name_);
    std::memcpy(out.data(), text_.data() + offset, out.size());
  }
  void CheckUnchanged() const override {}

 private:
  std::string text_;
  std::string name_;
};

// Bytes in memory, read in order.
class MemoryReader final : public InOrderReader {
 public:
  explicit MemoryReader(std::string bytes) : bytes_(std::move(bytes)) {}
  uint64_t Read(std::span<char> out) override {
    const uint64_t n = std::min<uint64_t>(out.size(), bytes_.size() - at_);
    std::memcpy(out.data(), bytes_.data() + at_, n);
    at_ += n;
    return n;
  }

 private:
  std::string bytes_;
  uint64_t at_ = 0;
};

// Bytes read before, then the rest of the input.
class Replay final : public InOrderReader {
 public:
  Replay(std::string head, bool ended, std::unique_ptr<InOrderReader> rest)
      : head_(std::move(head)), ended_(ended), rest_(std::move(rest)) {}
  uint64_t Read(std::span<char> out) override {
    const uint64_t n = std::min<uint64_t>(out.size(), head_.size() - at_);
    std::memcpy(out.data(), head_.data() + at_, n);
    at_ += n;
    if (at_ == head_.size() && !head_.empty()) {
      at_ = 0;
      head_ = std::string();
    }
    if (n == out.size() || ended_) return n;
    return n + rest_->Read(out.subspan(n));
  }
  void Stop() noexcept override { rest_->Stop(); }

 private:
  std::string head_;
  uint64_t at_ = 0;
  bool ended_;
  std::unique_ptr<InOrderReader> rest_;
};

// Inflates gzip: its members one after another, each with its CRC and length checked. Zero bytes after the last member
// are ignored; other bytes there are an error. See docs/design/csv.md.
class GzipReader final : public InOrderReader {
 public:
  GzipReader(std::unique_ptr<InOrderReader> raw, std::string path) : raw_(std::move(raw)), path_(std::move(path)) {
    std::memset(&stream_, 0, sizeof stream_);
    if (zng_inflateInit2(&stream_, 15 + 16) != Z_OK) throw std::bad_alloc();
  }
  ~GzipReader() override { zng_inflateEnd(&stream_); }
  GzipReader(const GzipReader&) = delete;
  GzipReader& operator=(const GzipReader&) = delete;
  void Stop() noexcept override {
    stopped_.store(true, std::memory_order_relaxed);
    raw_->Stop();
  }

  uint64_t Read(std::span<char> out) override {
    uint64_t given = 0;
    while (given < out.size() && !done_) {
      if (between_) {
        // After a member: another one, or zeros to the end.
        if (!Have(1)) {
          done_ = true;
          break;
        }
        if (in_[at_] == 0) {
          SkipZeros();
          break;
        }
        if (!Have(2) || in_[at_ + 1] != static_cast<char>(0x8b) || in_[at_] != static_cast<char>(0x1f)) {
          Trailing();
          break;
        }
        if (zng_inflateReset(&stream_) != Z_OK) {
          Invalid();
          break;
        }
        between_ = false;
      }
      if (at_ == end_) Have(1);
      stream_.next_in = reinterpret_cast<const uint8_t*>(in_.data() + at_);
      stream_.avail_in = static_cast<uint32_t>(end_ - at_);
      const uint64_t room = std::min<uint64_t>(out.size() - given, UINT_MAX);
      stream_.next_out = reinterpret_cast<uint8_t*>(out.data() + given);
      stream_.avail_out = static_cast<uint32_t>(room);
      const int status = zng_inflate(&stream_, Z_NO_FLUSH);
      at_ = end_ - stream_.avail_in;
      given += room - stream_.avail_out;
      if (status == Z_STREAM_END) {
        between_ = true;
      } else if (status == Z_BUF_ERROR || (status == Z_OK && at_ == end_ && raw_ended_ && stream_.avail_out)) {
        // No progress without more input, of which there is none.
        if (at_ == end_ && raw_ended_) {
          Fail("ends inside its gzip data");
          break;
        }
      } else if (status == Z_MEM_ERROR) {
        throw std::bad_alloc();
      } else if (status != Z_OK) {
        Invalid();
        break;
      }
    }
    return given;
  }

 private:
  // Whether at least `n` unread bytes are in the buffer, after reading more if needed.
  bool Have(uint64_t n) {
    while (end_ - at_ < n && !raw_ended_) {
      if (at_ > 0) {
        std::memmove(in_.data(), in_.data() + at_, end_ - at_);
        end_ -= at_;
        at_ = 0;
      }
      if (in_.empty()) in_.resize(uint64_t{256} << 10);
      const uint64_t want = in_.size() - end_;
      const uint64_t got = raw_->Read({in_.data() + end_, want});
      end_ += got;
      if (got < want) raw_ended_ = true;
    }
    return end_ - at_ >= n;
  }
  void SkipZeros() {
    for (;;) {
      for (; at_ < end_; ++at_)
        if (in_[at_] != 0) return Trailing();
      if (!Have(1)) break;
    }
    done_ = true;
  }
  // A stopped read ends early, which is no fault of the input. Read returns what it has then.
  void Fail(const std::string& what) {
    if (stopped_.load(std::memory_order_relaxed)) {
      done_ = true;
      return;
    }
    throw EngineError(ErrorCode::Invalid, "CSV file '" + path_ + "' " + what);
  }
  void Invalid() { Fail(std::string("is not valid gzip: ") + (stream_.msg ? stream_.msg : "the inflater failed")); }
  void Trailing() { Fail("has bytes after its gzip data that are neither zeros nor another gzip member"); }

  std::unique_ptr<InOrderReader> raw_;
  std::string path_;
  zng_stream stream_;
  std::vector<char> in_;
  uint64_t at_ = 0, end_ = 0;
  bool raw_ended_ = false, between_ = false, done_ = false;
  std::atomic<bool> stopped_{false};
};

// Inflates the input if it starts with the bytes 1f 8b.
std::unique_ptr<InOrderReader> Decoded(std::unique_ptr<InOrderReader> raw, const std::string& path) {
  std::string magic(2, '\0');
  magic.resize(raw->Read({magic.data(), magic.size()}));
  const bool gzip = magic == "\x1f\x8b";
  const bool ended = magic.size() < 2;
  auto replay = std::make_unique<Replay>(std::move(magic), ended, std::move(raw));
  if (gzip) return std::make_unique<GzipReader>(std::move(replay), path);
  return replay;
}

// Input read in order. Of one that can be read only once, the bytes that planning reads are kept and read again first.
// One that can be opened again, a regular gzip file, is opened for each pass instead.
class InOrderInput final : public CsvInput {
 public:
  using Opener = std::function<std::unique_ptr<InOrderReader>()>;
  // `once` reads the input that cannot be opened again; otherwise `open` opens it for each pass, and `check` checks it.
  InOrderInput(std::string path, std::unique_ptr<InOrderReader> once, Opener open = {}, std::function<void()> check = {})
      : path_(std::move(path)), once_(std::move(once)), open_(std::move(open)), check_(std::move(check)) {}
  uint64_t size() const override { return 0; }
  const std::string& path() const override { return path_; }
  void Read(uint64_t, std::span<char>) const override {
    throw EngineError(ErrorCode::Internal, "CSV input '" + path_ + "' is read only in order");
  }
  void CheckUnchanged() const override {
    if (check_) check_();
  }
  bool InOrder() const override { return true; }
  bool ReadOnce() const override { return !open_; }

  std::string Head(uint64_t bytes) override {
    std::lock_guard lock(mutex_);
    if (started_) throw EngineError(ErrorCode::Internal, "CSV input '" + path_ + "' was sampled after its scan started");
    // A file that can be opened again is read from its start each time, and keeps nothing between passes.
    if (open_) {
      std::string head;
      bool ended = false;
      Fill(*Decoded(open_(), path_), head, ended, bytes);
      return head;
    }
    if (!reader_) reader_ = Decoded(std::move(once_), path_);
    Fill(*reader_, head_, ended_, bytes);
    return head_.substr(0, std::min<uint64_t>(bytes, head_.size()));
  }

  std::unique_ptr<InOrderReader> Start() override {
    std::lock_guard lock(mutex_);
    if (open_) {
      started_ = true;
      return Decoded(open_(), path_);
    }
    if (started_)
      throw EngineError(ErrorCode::Invalid, "CSV file '" + path_ +
                                                "' can be read only once, from the start, and a query reads it again");
    started_ = true;
    if (!reader_) reader_ = Decoded(std::move(once_), path_);
    return std::make_unique<Replay>(std::move(head_), ended_, std::move(reader_));
  }

 private:
  // Reads into `head` until it has `bytes` bytes or the input ends.
  static void Fill(InOrderReader& reader, std::string& head, bool& ended, uint64_t bytes) {
    while (head.size() < bytes && !ended) {
      const uint64_t old = head.size();
      const uint64_t want = std::min(bytes - old, std::max<uint64_t>(old, uint64_t{64} << 10));
      head.resize(old + want);
      const uint64_t got = reader.Read({head.data() + old, want});
      head.resize(old + got);
      ended = got < want;
    }
  }

  const std::string path_;
  std::mutex mutex_;
  std::unique_ptr<InOrderReader> once_;    // until it is first read
  std::unique_ptr<InOrderReader> reader_;  // of input read once: the one that read head_
  const Opener open_;
  const std::function<void()> check_;
  std::string head_;
  bool ended_ = false;  // head_ holds all of the input
  bool started_ = false;
};

#if defined(_WIN32)
[[noreturn]] void Fail(const std::string& path, DWORD error = GetLastError()) {
  throw FileError({static_cast<int>(error), std::system_category()}, path);
}

// Closes the handle.
struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  explicit Handle(HANDLE h) : value(h) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() {
    if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
  }
};

// A file on disk, opened for each read, so that a scan of many files keeps open only those it reads.
class FileInput final : public CsvInput {
 public:
  struct Version {
    uint64_t volume = 0, index = 0;
    int64_t size = 0, written = 0;
    bool operator==(const Version&) const = default;
  };
  FileInput(std::string path, Version version) : path_(std::move(path)), version_(version) {}
  static bool Describe(HANDLE file, Version& version) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) return false;
    version = {info.dwVolumeSerialNumber, (uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow,
               static_cast<int64_t>((uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow),
               static_cast<int64_t>((uint64_t(info.ftLastWriteTime.dwHighDateTime) << 32) |
                                    info.ftLastWriteTime.dwLowDateTime)};
    return true;
  }
  static HANDLE OpenPath(const std::string& path, DWORD access) {
    return CreateFileW(win32::Widen(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
  }
  uint64_t size() const override { return static_cast<uint64_t>(version_.size); }
  const std::string& path() const override { return path_; }
  void Read(uint64_t offset, std::span<char> out) const override {
    // The file at the path is the one that was planned, before and after the read.
    Handle file(OpenPath(path_, GENERIC_READ));
    if (file.value == INVALID_HANDLE_VALUE) {
      // A path that is gone changed; any other failure, such as no handles left, is the system's own error.
      const DWORD error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) Changed(path_);
      Fail(path_, error);
    }
    Version now;
    if (!Describe(file.value, now) || now != version_) Changed(path_);
    while (!out.empty()) {
      DWORD got = 0;
      if (!win32::TransferAt(false, file.value, offset, out.data(), win32::Chunk(out.size()), &got)) Fail(path_);
      if (got == 0) Changed(path_);
      offset += got;
      out = out.subspan(got);
    }
    if (!Describe(file.value, now) || now != version_) Changed(path_);
  }
  void CheckUnchanged() const override {
    Handle again(OpenPath(path_, 0));
    Version now;
    if (again.value == INVALID_HANDLE_VALUE || !Describe(again.value, now) || now != version_) Changed(path_);
  }

 private:
  std::string path_;
  Version version_;
};
// Reads a handle in order, and closes it. A pipe ignores the offset.
class HandleReader final : public InOrderReader {
 public:
  HandleReader(HANDLE handle, std::string path, bool pipe)
      : handle_(handle), stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), path_(std::move(path)), pipe_(pipe) {
    if (!stop_.value) {
      stop_.value = INVALID_HANDLE_VALUE;
      Fail(path_);
    }
  }
  // The stop event stays set. A transfer waits on it together with its own completion, so a stop just before the
  // transfer starts ends it too, and no transfer starts once it is set.
  uint64_t Read(std::span<char> out) override {
    uint64_t given = 0;
    while (given < out.size() && !ended_ && WaitForSingleObject(stop_.value, 0) != WAIT_OBJECT_0) {
      OVERLAPPED request{};
      request.Offset = static_cast<DWORD>(offset_);
      request.OffsetHigh = static_cast<DWORD>(offset_ >> 32);
      request.hEvent = win32::ThreadEvent();
      if (!request.hEvent) Fail(path_);
      DWORD got = 0;
      const BOOL started = ::ReadFile(handle_.value, out.data() + given, win32::Chunk(out.size() - given), nullptr,
                                      &request);
      DWORD error = started ? ERROR_SUCCESS : GetLastError();
      bool stopped = false;
      if (started || error == ERROR_IO_PENDING) {
        if (!started) {
          const HANDLE waits[2] = {request.hEvent, stop_.value};
          if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            stopped = true;
            CancelIoEx(handle_.value, &request);
          }
        }
        // Waits until the buffer is no longer in use, also after a cancel.
        error = GetOverlappedResult(handle_.value, &request, &got, TRUE) ? ERROR_SUCCESS : GetLastError();
      }
      offset_ += got;
      given += got;
      if (stopped || error == ERROR_OPERATION_ABORTED) break;
      if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF) {
        ended_ = true;
        break;
      }
      if (error != ERROR_SUCCESS) Fail(path_, error);
      // A pipe ends only when it breaks: a read of no bytes is a writer's empty write. A file, a console or another
      // device ends with a read of no bytes.
      if (got == 0 && !pipe_) {
        ended_ = true;
        break;
      }
    }
    return given;
  }
  // CancelIoEx ends a read that waits inside ReadFile, as a console's does: Windows ignores FILE_FLAG_OVERLAPPED there.
  void Stop() noexcept override {
    SetEvent(stop_.value);
    CancelIoEx(handle_.value, nullptr);
  }

 private:
  Handle handle_;
  Handle stop_;
  std::string path_;
  bool pipe_;
  bool ended_ = false;
  uint64_t offset_ = 0;
};
#else
[[noreturn]] void Fail(const std::string& path, int error = errno) {
  throw FileError({error, std::generic_category()}, path);
}

// Closes the descriptor.
struct Descriptor {
  int value = -1;
  explicit Descriptor(int fd) : value(fd) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  ~Descriptor() {
    if (value >= 0) ::close(value);
  }
};

// A regular file, opened for each read, so that a scan of many files keeps open only those it reads.
class FileInput final : public CsvInput {
 public:
  struct Version {
    dev_t device = 0;
    ino_t inode = 0;
    int64_t size = 0;
    std::pair<time_t, long> written{};
    bool operator==(const Version&) const = default;
  };
  static Version Describe(const struct stat& stat) {
#if defined(__APPLE__)
    const auto& written = stat.st_mtimespec;
#else
    const auto& written = stat.st_mtim;
#endif
    return {stat.st_dev, stat.st_ino, stat.st_size, {written.tv_sec, written.tv_nsec}};
  }
  FileInput(std::string path, Version version) : path_(std::move(path)), version_(version) {}
  uint64_t size() const override { return static_cast<uint64_t>(version_.size); }
  const std::string& path() const override { return path_; }
  void Read(uint64_t offset, std::span<char> out) const override {
    // The file at the path is the one that was planned, before and after the read.
    Descriptor fd(::open(path_.c_str(), O_RDONLY | O_CLOEXEC));
    // A path that is gone changed; any other failure, such as no descriptors left, is the system's own error.
    if (fd.value < 0) errno == ENOENT ? Changed(path_) : Fail(path_);
    struct stat stat;
    if (::fstat(fd.value, &stat) < 0 || !(Describe(stat) == version_)) Changed(path_);
    while (!out.empty()) {
      const ssize_t got = ::pread(fd.value, out.data(), out.size(), static_cast<off_t>(offset));
      if (got < 0) {
        if (errno == EINTR) continue;
        Fail(path_);
      }
      if (got == 0) Changed(path_);
      offset += static_cast<uint64_t>(got);
      out = out.subspan(static_cast<size_t>(got));
    }
    if (::fstat(fd.value, &stat) < 0 || !(Describe(stat) == version_)) Changed(path_);
  }
  void CheckUnchanged() const override {
    struct stat stat;
    if (::stat(path_.c_str(), &stat) < 0 || !(Describe(stat) == version_)) Changed(path_);
  }

 private:
  std::string path_;
  Version version_;
};

// Reads a descriptor in order, and closes it. A read waits together with a pipe that Stop writes to, so that a query
// that has its rows does not wait for a writer that is silent.
class DescriptorReader final : public InOrderReader {
 public:
  DescriptorReader(int fd, std::string path) : fd_(fd), path_(std::move(path)) {
    int ends[2];
    if (::pipe(ends) < 0) Fail(path_);
    wake_read_.value = ends[0];
    wake_write_.value = ends[1];
    for (int end : ends)
      if (::fcntl(end, F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(end, F_SETFL, O_NONBLOCK) < 0) Fail(path_);
  }
  uint64_t Read(std::span<char> out) override {
    uint64_t given = 0;
    while (given < out.size()) {
      if (const int ready = Wait(); ready < 0) {
        if (errno == EINTR) continue;
        Fail(path_);
      } else if (ready == 0) {
        break;  // stopped
      }
      const ssize_t got = ::read(fd_.value, out.data() + given, std::min<uint64_t>(out.size() - given, uint64_t{1} << 30));
      if (got < 0) {
        if (errno == EINTR || errno == EAGAIN) continue;
        Fail(path_);
      }
      if (got == 0) break;
      given += static_cast<uint64_t>(got);
    }
    return given;
  }
  void Stop() noexcept override {
    const char byte = 0;
    [[maybe_unused]] const auto written = ::write(wake_write_.value, &byte, 1);
  }

 private:
  // 1 when the descriptor has bytes or has ended, 0 when stopped, -1 on an error.
  int Wait() {
#if defined(__APPLE__)
    // macOS's poll never reports that the writer of a named pipe closed it; select does. A descriptor that select cannot
    // take is read without waiting for a stop.
    if (fd_.value >= FD_SETSIZE || wake_read_.value >= FD_SETSIZE) return 1;
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(fd_.value, &ready);
    FD_SET(wake_read_.value, &ready);
    if (::select(std::max(fd_.value, wake_read_.value) + 1, &ready, nullptr, nullptr, nullptr) < 0) return -1;
    return FD_ISSET(wake_read_.value, &ready) ? 0 : 1;
#else
    pollfd waits[2] = {{fd_.value, POLLIN, 0}, {wake_read_.value, POLLIN, 0}};
    if (::poll(waits, 2, -1) < 0) return -1;
    return waits[1].revents ? 0 : 1;
#endif
  }

  Descriptor fd_;
  std::string path_;
  Descriptor wake_read_{-1}, wake_write_{-1};
};
#endif

}  // namespace

std::shared_ptr<CsvInput> CsvInput::FromText(std::string text, std::string name) {
  return std::make_shared<TextInput>(std::move(text), std::move(name));
}

std::shared_ptr<CsvInput> CsvInput::FromStream(std::string bytes, std::string name) {
  return std::make_shared<InOrderInput>(name, std::make_unique<MemoryReader>(std::move(bytes)));
}

std::string CsvInput::Head(uint64_t) {
  throw EngineError(ErrorCode::Internal, "CSV input '" + path() + "' is read at any offset");
}

std::unique_ptr<InOrderReader> CsvInput::Start() {
  throw EngineError(ErrorCode::Internal, "CSV input '" + path() + "' is read at any offset");
}

std::shared_ptr<CsvInput> CsvInput::Open(const std::string& path) {
#if defined(_WIN32)
  Handle file(CreateFileW(win32::Widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
  if (file.value == INVALID_HANDLE_VALUE) Fail(path);
  if (GetFileType(file.value) == FILE_TYPE_DISK) {
    FileInput::Version version;
    if (!FileInput::Describe(file.value, version)) Fail(path);
    char magic[2] = {};
    DWORD got = 0;
    if (!win32::TransferAt(false, file.value, 0, magic, 2, &got) && GetLastError() != ERROR_HANDLE_EOF) Fail(path);
    if (got < 2 || magic[0] != '\x1f' || magic[1] != '\x8b') return std::make_shared<FileInput>(path, version);
    // Gzip, opened for each pass and checked as a file read at any offset is.
    auto open = [path, version]() -> std::unique_ptr<InOrderReader> {
      HANDLE handle = FileInput::OpenPath(path, GENERIC_READ);
      if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) Changed(path);
        Fail(path, error);
      }
      auto reader = std::make_unique<HandleReader>(handle, path, false);
      FileInput::Version now;
      if (!FileInput::Describe(handle, now) || now != version) Changed(path);
      return reader;
    };
    auto check = [path, version] {
      Handle again(FileInput::OpenPath(path, 0));
      FileInput::Version now;
      if (again.value == INVALID_HANDLE_VALUE || !FileInput::Describe(again.value, now) || now != version) Changed(path);
    };
    return std::make_shared<InOrderInput>(path, nullptr, std::move(open), std::move(check));
  }
  // A pipe or a console: read in order, once, from the handle that is open, since opening a named pipe again would
  // take another instance of it.
  const bool pipe = GetFileType(file.value) == FILE_TYPE_PIPE;
  HANDLE handle = file.value;
  file.value = INVALID_HANDLE_VALUE;
  return std::make_shared<InOrderInput>(path, std::make_unique<HandleReader>(handle, path, pipe));
#else
  // A descriptor of the process is duplicated, so that it goes on where it is, as standard input does.
  const auto descriptor = DescriptorOf(path);
  Descriptor fd(descriptor ? ::fcntl(*descriptor, F_DUPFD_CLOEXEC, 0) : ::open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (fd.value < 0) Fail(path);
  struct stat stat;
  if (::fstat(fd.value, &stat) < 0) Fail(path);
  if (S_ISDIR(stat.st_mode)) Fail(path, EISDIR);
  if (S_ISREG(stat.st_mode) && !descriptor) {
    const auto version = FileInput::Describe(stat);
    char magic[2] = {};
    ssize_t got = 0;
    do got = ::pread(fd.value, magic, sizeof magic, 0);
    while (got < 0 && errno == EINTR);
    if (got < 0) Fail(path);
    if (got < 2 || magic[0] != '\x1f' || magic[1] != '\x8b') return std::make_shared<FileInput>(path, version);
    // Gzip, opened for each pass and checked as a file read at any offset is.
    auto open = [path, version]() -> std::unique_ptr<InOrderReader> {
      const int raw = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (raw < 0) errno == ENOENT ? Changed(path) : Fail(path);
      auto reader = std::make_unique<DescriptorReader>(raw, path);
      struct stat now;
      if (::fstat(raw, &now) < 0 || !(FileInput::Describe(now) == version)) Changed(path);
      return reader;
    };
    auto check = [path, version] {
      struct stat now;
      if (::stat(path.c_str(), &now) < 0 || !(FileInput::Describe(now) == version)) Changed(path);
    };
    return std::make_shared<InOrderInput>(path, nullptr, std::move(open), std::move(check));
  }
  // Standard input, also from a regular file, a named pipe or a device: read in order, once.
  const int raw = fd.value;
  fd.value = -1;
  return std::make_shared<InOrderInput>(path, std::make_unique<DescriptorReader>(raw, path));
#endif
}

}  // namespace quixote::detail::csv
