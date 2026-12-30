// SPDX-License-Identifier: MIT
#pragma once

// Gzip for tests, from the vendored zlib-ng. Link quixote_zlib_ng.

#include "csv/zlib_ng_names.h"
#include <zlib-ng.h>
#include <cstring>
#include <stdexcept>
#include <string>

namespace quixote::test {

// One gzip member of `text`.
inline std::string Gzip(const std::string& text, int level = 6) {
  zng_stream stream;
  std::memset(&stream, 0, sizeof stream);
  if (zng_deflateInit2(&stream, level, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
    throw std::runtime_error("deflateInit2");
  std::string out(zng_deflateBound(&stream, text.size()) + 32, '\0');
  stream.next_in = reinterpret_cast<const uint8_t*>(text.data());
  stream.avail_in = static_cast<uint32_t>(text.size());
  stream.next_out = reinterpret_cast<uint8_t*>(out.data());
  stream.avail_out = static_cast<uint32_t>(out.size());
  const int status = zng_deflate(&stream, Z_FINISH);
  out.resize(out.size() - stream.avail_out);
  zng_deflateEnd(&stream);
  if (status != Z_STREAM_END) throw std::runtime_error("deflate");
  return out;
}

}  // namespace quixote::test
