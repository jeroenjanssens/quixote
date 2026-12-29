// SPDX-License-Identifier: MIT
#include "csv/file.h"
#include "file_error.h"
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

// Closes the handle unless it is given away.
struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  explicit Handle(HANDLE h) : value(h) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() {
    if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
  }
  HANDLE Release() { return std::exchange(value, INVALID_HANDLE_VALUE); }
};

class FileInput final : public CsvInput {
 public:
  struct Version {
    uint64_t volume = 0, index = 0;
    int64_t size = 0, written = 0;
    bool operator==(const Version&) const = default;
  };
  FileInput(HANDLE file, std::string path, Version version)
      : file_(file), path_(std::move(path)), version_(version) {}
  ~FileInput() override { CloseHandle(file_); }
  static bool Describe(HANDLE file, Version& version) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) return false;
    version = {info.dwVolumeSerialNumber, (uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow,
               static_cast<int64_t>((uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow),
               static_cast<int64_t>((uint64_t(info.ftLastWriteTime.dwHighDateTime) << 32) |
                                    info.ftLastWriteTime.dwLowDateTime)};
    return true;
  }
  uint64_t size() const override { return static_cast<uint64_t>(version_.size); }
  const std::string& path() const override { return path_; }
  void Read(uint64_t offset, std::span<char> out) const override {
    while (!out.empty()) {
      DWORD got = 0;
      if (!win32::TransferAt(false, file_, offset, out.data(), win32::Chunk(out.size()), &got)) Fail(path_);
      if (got == 0) Changed(path_);
      offset += got;
      out = out.subspan(got);
    }
  }
  void CheckUnchanged() const override {
    // The open handle sees changes in place; the path, a file renamed over it.
    Version now, at_path;
    if (!Describe(file_, now) || now != version_) Changed(path_);
    Handle again(CreateFileW(win32::Widen(path_).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (again.value == INVALID_HANDLE_VALUE || !Describe(again.value, at_path) || at_path != version_) Changed(path_);
  }

 private:
  HANDLE file_;
  std::string path_;
  Version version_;
};
#else
[[noreturn]] void Fail(const std::string& path, int error = errno) {
  throw FileError({error, std::generic_category()}, path);
}

// Closes the descriptor unless it is given away.
struct Descriptor {
  int value = -1;
  explicit Descriptor(int fd) : value(fd) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  ~Descriptor() {
    if (value >= 0) ::close(value);
  }
  int Release() { return std::exchange(value, -1); }
};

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
  FileInput(int fd, std::string path, Version version) : fd_(fd), path_(std::move(path)), version_(version) {}
  ~FileInput() override { ::close(fd_); }
  uint64_t size() const override { return static_cast<uint64_t>(version_.size); }
  const std::string& path() const override { return path_; }
  void Read(uint64_t offset, std::span<char> out) const override {
    while (!out.empty()) {
      const ssize_t got = ::pread(fd_, out.data(), out.size(), static_cast<off_t>(offset));
      if (got < 0) {
        if (errno == EINTR) continue;
        Fail(path_);
      }
      if (got == 0) Changed(path_);
      offset += static_cast<uint64_t>(got);
      out = out.subspan(static_cast<size_t>(got));
    }
  }
  void CheckUnchanged() const override {
    // The descriptor sees changes in place; the path, a file renamed over it.
    struct stat stat;
    if (::fstat(fd_, &stat) < 0 || !(Describe(stat) == version_)) Changed(path_);
    if (::stat(path_.c_str(), &stat) < 0 || !(Describe(stat) == version_)) Changed(path_);
  }

 private:
  int fd_;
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
    auto input = std::make_shared<FileInput>(file.value, path, version);
    file.Release();
    return input;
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
  Descriptor fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (fd.value < 0) Fail(path);
  struct stat stat;
  if (::fstat(fd.value, &stat) < 0) Fail(path);
  if (S_ISDIR(stat.st_mode)) Fail(path, EISDIR);
  if (S_ISREG(stat.st_mode)) {
    auto input = std::make_shared<FileInput>(fd.value, path, FileInput::Describe(stat));
    fd.Release();
    return input;
  }
  // Standard input, a named pipe or a device: read it whole, once.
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
