// SPDX-License-Identifier: MIT
#pragma once
#include <charconv>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace quixote::detail {
// Paths cross the API as UTF-8 strings. On Windows a std::filesystem::path
// built from a std::string would use the ANSI code page instead; elsewhere
// path bytes pass through unchanged.
inline std::filesystem::path PathFromText(std::string_view text) {
#if defined(_WIN32)
  return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
#else
  return std::filesystem::path(std::string(text));
#endif
}
// The descriptor of the process that a path names, as /dev/stdin names 0 and /dev/fd/3 names 3. Such a path is a
// stream even when it leads to a regular file, as in `program < data.csv`. Whoever reads or writes it duplicates the
// descriptor: opening the path again gives the same open file on macOS, but on Linux a new one at offset 0 and without
// O_APPEND.
inline std::optional<int> DescriptorOf(std::string_view path) {
  if (path == "/dev/stdin") return 0;
  if (path == "/dev/stdout") return 1;
  if (path == "/dev/stderr") return 2;
  for (const std::string_view prefix : {"/dev/fd/", "/proc/self/fd/"}) {
    if (!path.starts_with(prefix)) continue;
    const auto digits = path.substr(prefix.size());
    int number = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), number);
    if (digits.empty() || error != std::errc() || end != digits.data() + digits.size() || number < 0) return std::nullopt;
    return number;
  }
  return std::nullopt;
}
inline bool IsDescriptorPath(std::string_view path) { return DescriptorOf(path).has_value(); }
inline std::string PathText(const std::filesystem::path& path) {
#if defined(_WIN32)
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
  return path.native();
#endif
}
}  // namespace quixote::detail
