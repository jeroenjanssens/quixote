// SPDX-License-Identifier: MIT
#pragma once

// The bytes of a CSV input. A regular file is read at any offset and must not change between planning and reading. An
// input that can be read only once, such as standard input or a named pipe, is read whole when it is opened: a first
// step, which docs/design/csv.md describes.

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace quixote::detail::csv {

class CsvInput {
 public:
  virtual ~CsvInput() = default;
  // Throws FileError if the path cannot be opened.
  static std::shared_ptr<CsvInput> Open(const std::string& path);
  // For tests and in-memory text.
  static std::shared_ptr<CsvInput> FromText(std::string text, std::string name);

  virtual uint64_t size() const = 0;
  virtual const std::string& path() const = 0;
  // Fills `out` from `offset`. Throws FileError if the input is shorter than that. It notices no other change: the
  // caller calls CheckUnchanged after it has read.
  virtual void Read(uint64_t offset, std::span<char> out) const = 0;
  // Throws FileError if the input changed since it was opened, in place or by another file at its path.
  virtual void CheckUnchanged() const = 0;
};

}  // namespace quixote::detail::csv
