// SPDX-License-Identifier: MIT
#pragma once

// The bytes of a CSV input. A regular file is read at any offset and must not change between planning and reading. It
// is opened for each read, so that a scan of many files keeps open only those that it reads. Standard input, a named
// pipe and gzip are read in order, from the start, as docs/design/csv.md describes. Input that starts with the bytes
// 1f 8b is gzip, whatever its name, and is inflated as it is read.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace quixote::detail::csv {

// Reads input in order.
class InOrderReader {
 public:
  virtual ~InOrderReader() = default;
  // Fills `out` from where the last read ended. Returns how many bytes it gave, fewer than out.size() only at the end
  // of the input. Throws FileError if the input cannot be read, and EngineError if its gzip is not valid.
  virtual uint64_t Read(std::span<char> out) = 0;
  // Nobody needs more bytes: a read that waits for them, and every later one, ends with what it has. From any thread.
  virtual void Stop() noexcept {}
};

class CsvInput {
 public:
  virtual ~CsvInput() = default;
  // Throws FileError if the path cannot be opened.
  static std::shared_ptr<CsvInput> Open(const std::string& path);
  // For tests and in-memory text.
  static std::shared_ptr<CsvInput> FromText(std::string text, std::string name);
  // For tests: bytes read in order and only once, as from a pipe, and inflated if they are gzip.
  static std::shared_ptr<CsvInput> FromStream(std::string bytes, std::string name);

  virtual uint64_t size() const = 0;
  virtual const std::string& path() const = 0;
  // Fills `out` from `offset`. Throws FileError if the input is shorter than that, or if the file at the path is no
  // longer the one that was opened, before or after the read.
  virtual void Read(uint64_t offset, std::span<char> out) const = 0;
  // Throws FileError if the input changed since it was opened, in place or by another file at its path. Read checks
  // that too; this is for a caller that has read nothing since its last check.
  virtual void CheckUnchanged() const = 0;

  // Whether the input is read only in order, from the start. Such input has no size, and size and Read are not used.
  virtual bool InOrder() const { return false; }
  // Of input read in order: whether that works only once, as with a pipe, whose writer can take as long as it likes.
  virtual bool ReadOnce() const { return false; }
  // Of input read in order: its first `bytes` bytes, fewer only if it ends before. Planning may ask again, for any
  // number of bytes, until Start. Input that can be read only once keeps them for Start; other input keeps nothing.
  virtual std::string Head(uint64_t bytes);
  // Of input read in order: a reader from its start. Throws EngineError if the input can be read only once and was.
  virtual std::unique_ptr<InOrderReader> Start();
};

}  // namespace quixote::detail::csv
