// SPDX-License-Identifier: MIT
#include "csv/file.h"
#include "file_error.h"
#include <cstring>
#include <utility>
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
    Version now;
    if (!Describe(file_, now) || now != version_) Changed(path_);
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
    struct stat stat;
    if (::fstat(fd_, &stat) < 0 || !(Describe(stat) == version_)) Changed(path_);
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
  HANDLE file = CreateFileW(win32::Widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
  if (file == INVALID_HANDLE_VALUE) Fail(path);
  if (GetFileType(file) == FILE_TYPE_DISK) {
    FileInput::Version version;
    if (!FileInput::Describe(file, version)) {
      const auto error = GetLastError();
      CloseHandle(file);
      Fail(path, error);
    }
    return std::make_shared<FileInput>(file, path, version);
  }
  // A pipe or a console: read it whole, with a handle for plain reads.
  CloseHandle(file);
  file = CreateFileW(win32::Widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) Fail(path);
  std::string text;
  char buffer[1 << 16];
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(file, buffer, sizeof buffer, &got, nullptr) || got == 0) break;
    text.append(buffer, got);
  }
  CloseHandle(file);
  return std::make_shared<TextInput>(std::move(text), path);
#else
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) Fail(path);
  struct stat stat;
  if (::fstat(fd, &stat) < 0) {
    const int error = errno;
    ::close(fd);
    Fail(path, error);
  }
  if (S_ISDIR(stat.st_mode)) {
    ::close(fd);
    Fail(path, EISDIR);
  }
  if (S_ISREG(stat.st_mode)) return std::make_shared<FileInput>(fd, path, FileInput::Describe(stat));
  // Standard input, a named pipe or a device: read it whole, once.
  std::string text;
  char buffer[1 << 16];
  for (;;) {
    const ssize_t got = ::read(fd, buffer, sizeof buffer);
    if (got < 0) {
      if (errno == EINTR) continue;
      const int error = errno;
      ::close(fd);
      Fail(path, error);
    }
    if (got == 0) break;
    text.append(buffer, static_cast<size_t>(got));
  }
  ::close(fd);
  return std::make_shared<TextInput>(std::move(text), path);
#endif
}

}  // namespace quixote::detail::csv
