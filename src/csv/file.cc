// SPDX-License-Identifier: MIT
#include "csv/file.h"
#include "file_error.h"
#include "path_text.h"
#include <cstring>
#include <utility>
#include <vector>
#if defined(_WIN32)
#include "win32.h"
#else
#include <cerrno>
#include <fcntl.h>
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
#endif

}  // namespace

std::shared_ptr<CsvInput> CsvInput::FromText(std::string text, std::string name) {
  return std::make_shared<TextInput>(std::move(text), std::move(name));
}

std::shared_ptr<CsvInput> CsvInput::Open(const std::string& path) {
#if defined(_WIN32)
  Handle file(CreateFileW(win32::Widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
  if (file.value == INVALID_HANDLE_VALUE) Fail(path);
  if (GetFileType(file.value) == FILE_TYPE_DISK) {
    FileInput::Version version;
    if (!FileInput::Describe(file.value, version)) Fail(path);
    return std::make_shared<FileInput>(path, version);
  }
  // A pipe or a console: read it whole, from the handle that is open, since opening a named pipe again would take
  // another instance of it. A pipe ignores the offset.
  // A pipe ends only when it breaks: a read of no bytes is a writer's empty write. A console or another device ends
  // with a read of no bytes.
  const bool pipe = GetFileType(file.value) == FILE_TYPE_PIPE;
  std::string text;
  std::vector<char> buffer(1 << 16);
  for (;;) {
    DWORD got = 0;
    if (!win32::TransferAt(false, file.value, text.size(), buffer.data(), static_cast<DWORD>(buffer.size()), &got)) {
      const DWORD error = GetLastError();
      if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF) break;
      Fail(path, error);
    }
    if (got == 0 && !pipe) break;
    text.append(buffer.data(), got);
  }
  return std::make_shared<TextInput>(std::move(text), path);
#else
  // A descriptor of the process is duplicated, so that it goes on where it is, as standard input does.
  const auto descriptor = DescriptorOf(path);
  Descriptor fd(descriptor ? ::fcntl(*descriptor, F_DUPFD_CLOEXEC, 0) : ::open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (fd.value < 0) Fail(path);
  struct stat stat;
  if (::fstat(fd.value, &stat) < 0) Fail(path);
  if (S_ISDIR(stat.st_mode)) Fail(path, EISDIR);
  if (S_ISREG(stat.st_mode) && !descriptor) return std::make_shared<FileInput>(path, FileInput::Describe(stat));
  // Standard input, also from a regular file, a named pipe or a device: read it whole, once.
  std::string text;
  std::vector<char> buffer(1 << 16);
  for (;;) {
    const ssize_t got = ::read(fd.value, buffer.data(), buffer.size());
    if (got < 0) {
      if (errno == EINTR) continue;
      Fail(path);
    }
    if (got == 0) break;
    text.append(buffer.data(), static_cast<size_t>(got));
  }
  return std::make_shared<TextInput>(std::move(text), path);
#endif
}

}  // namespace quixote::detail::csv
