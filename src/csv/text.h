// SPDX-License-Identifier: MIT
#pragma once

// Text of CSV fields: UTF-8 validation, Latin-1 to UTF-8, and how names compare.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include "utf8_check.h"

namespace quixote::detail {
// Of src/sql/catalog.h, which is heavy to include here.
std::string FoldAscii(std::string_view text);
}  // namespace quixote::detail

namespace quixote::detail::csv {

// Whether `text` is well-formed UTF-8, by the core's check, which has SIMD versions.
inline bool IsValidUtf8(std::string_view text) {
  return ValidUtf8(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

inline void AppendLatin1AsUtf8(std::string_view text, std::string& out) {
  for (const char byte : text) {
    const auto c = static_cast<unsigned char>(byte);
    if (c < 0x80) {
      out += byte;
    } else {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
}

// ASCII letters in lower case, others as they are: the function with which SQL compares names.
using quixote::detail::FoldAscii;

}  // namespace quixote::detail::csv
