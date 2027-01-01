// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdio>
#include <memory>
#include <memory_resource>
#include <span>
#include <vector>
#include "write_file.h"

namespace quixote::detail::parquet_write {
// Data chunks are published in order. Spool their compact indexes so only
// one column's page statistics need to fit in the writer's working grant.
// The first ones stay in memory. Most files have no more, and need no temporary file then.
class IndexSpool {
 public:
  // `limit` is that of the query. A small one can be just enough without this, so then all goes to the file.
  IndexSpool(std::pmr::memory_resource* resource, std::size_t limit) : most_(MostMemory(limit)), memory_(resource) {}
  static constexpr std::size_t MostMemory(std::size_t limit) { return limit < (64 << 20) ? 0 : 64 << 10; }
  void Append(std::span<const std::byte>);
  void CopyTo(WriteFile&);
 private:
  struct Close { void operator()(std::FILE* f) const { std::fclose(f); } };
  void WriteToFile(std::span<const std::byte>);
  const std::size_t most_;
  std::pmr::vector<std::byte> memory_;
  std::unique_ptr<std::FILE, Close> file_;
};
}  // namespace quixote::detail::parquet_write
