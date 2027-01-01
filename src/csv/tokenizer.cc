// SPDX-License-Identifier: MIT
#include "csv/tokenizer.h"

namespace quixote::detail::csv {

namespace {

// Appends the inside of a quoted field, bytes[begin, end), with its escapes taken out.
void Unescape(const char* data, uint64_t begin, uint64_t end, const Dialect& dialect, std::string& out) {
  const bool doubled = dialect.escape == dialect.quote;
  for (uint64_t i = begin; i < end; ++i) {
    const char c = data[i];
    if (doubled ? c == dialect.quote : c == dialect.escape) {
      if (i + 1 < end) ++i;
      out += data[i];
    } else {
      out += c;
    }
  }
}

}  // namespace

std::string_view Decode(std::span<const char> bytes, uint64_t begin, uint64_t end, uint8_t flags,
                        const Dialect& dialect, std::string& scratch) {
  const char* data = bytes.data();
  if (!(flags & (kFieldEscaped | kFieldMixed))) return {data + begin, end - begin};
  scratch.clear();
  if (!(flags & kFieldMixed)) {
    Unescape(data, begin, end, dialect, scratch);
    return scratch;
  }
  // From the opening quote, or from the start of a quoted part that began before these bytes: find the closing
  // quote, then keep the rest as it is.
  uint64_t i = flags & kFieldQuoted ? begin : begin + 1;
  const bool doubled = dialect.escape == dialect.quote;
  const uint64_t inside = i;
  for (; i < end; ++i) {
    const char c = data[i];
    if (!doubled && c == dialect.escape) {
      ++i;
    } else if (c == dialect.quote) {
      if (doubled && i + 1 < end && data[i + 1] == dialect.quote) {
        ++i;
        continue;
      }
      break;
    }
  }
  Unescape(data, inside, i, dialect, scratch);
  if (i < end) scratch.append(data + i + 1, end - i - 1);
  return scratch;
}

}  // namespace quixote::detail::csv
