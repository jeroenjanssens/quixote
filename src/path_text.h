// SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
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
// Whether a path names a descriptor of the process, as /dev/stdin does. It is a stream even when it comes from a
// regular file, as in `program < data.csv`: opening it again gives the same descriptor, not the file.
inline bool IsDescriptorPath(std::string_view path) {
  return path == "/dev/stdin" || path.starts_with("/dev/fd/") || path.starts_with("/proc/self/fd/");
}
inline std::string PathText(const std::filesystem::path& path) {
#if defined(_WIN32)
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
  return path.native();
#endif
}
}  // namespace quixote::detail
