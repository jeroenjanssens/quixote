// SPDX-License-Identifier: MIT
#pragma once
#include <optional>
#include <string>

namespace quixote::detail {
// The options of COPY ... TO, which the parser has checked for the format.
struct FileWriteOptions {
  std::string compression;  // Empty: the format's default.
  std::optional<int> compression_level;
  bool overwrite = true;
  std::optional<char> delimiter;  // CSV
  std::optional<bool> header;     // CSV
};
}  // namespace quixote::detail
