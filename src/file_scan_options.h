// SPDX-License-Identifier: MIT
#pragma once
#include <compare>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace quixote::detail {
// A named argument of read_csv(...): its lower-case name and its value, which is TRUE or FALSE, a whole number, a
// text, a list of texts, or a struct of texts such as {'a': 'BIGINT'}.
struct FileOption {
  using Pairs = std::vector<std::pair<std::string, std::string>>;
  std::string name;
  std::variant<bool, int64_t, std::string, std::vector<std::string>, Pairs> value;
  auto operator<=>(const FileOption&) const = default;
};

// The arguments of read_<format>(path, name => value) that have a name.
struct FileScanOptions {
  bool binary_as_string = false, union_by_name = false;  // See ParquetScanOptions.
  std::vector<FileOption> options;  // Of read_csv, in the order given.
  auto operator<=>(const FileScanOptions&) const = default;
};
}  // namespace quixote::detail
