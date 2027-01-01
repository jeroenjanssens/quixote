// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace quixote::detail {
// Normal methods run on the I/O executor. Cancellation is nonblocking and may
// run concurrently; destruction removes unpublished data after accepted I/O drains.
class WriteFile {
 public:
  virtual ~WriteFile() = default;
  virtual void Write(std::span<const std::byte>) = 0;
  // The parts one after another.
  virtual void WriteMany(std::span<const std::span<const std::byte>>);
  virtual void Finish() = 0;
  virtual void RequestCancel() noexcept = 0;
  virtual bool CallsApplication() const noexcept { return false; }
};
// What errors and profiles call a write, such as "Parquet" and "ParquetWrite.IO", which live as long as the program, and
// whether the format can be written to a stream.
struct WriteFileNames {
  const char* format;
  const char* profile;
  bool streams = false;
};
inline constexpr WriteFileNames kParquetFile{"Parquet", "ParquetWrite.IO"}, kCsvFile{"CSV", "CsvWrite.IO", true};
// A file at `path`, which appears there only when Finish() returns. Until then it has a temporary name beside it, and
// with `overwrite` it replaces whatever has the name, also a FIFO or a link.
// For a format that `streams`, standard output, a device, a FIFO and a path such as /dev/fd/1 are written directly and
// in order instead: they can be neither renamed nor read back, and the bytes are for whoever reads them.
std::shared_ptr<WriteFile> OpenWriteFile(const std::string& path, bool overwrite, std::function<bool()> cancelled = {},
                                         WriteFileNames names = kParquetFile);
// For a program that is about to end without running destructors, as the quixote program does a second after Ctrl-C:
// removes the temporary files of the outputs that are not published, and lets no output be published after it. A file
// that is published stays.
void DiscardUnpublishedFiles() noexcept;
}  // namespace quixote::detail
