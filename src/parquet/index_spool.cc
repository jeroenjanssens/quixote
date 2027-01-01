// SPDX-License-Identifier: MIT
#include "index_spool.h"
#include "quixote/error.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <string>

namespace quixote::detail::parquet_write {
namespace {
[[noreturn]] void IOError(const char* action) {
  const int error = errno;
  throw EngineError(ErrorCode::IO, std::string(action) + ": " + std::strerror(error));
}
}  // namespace
void IndexSpool::Append(std::span<const std::byte> bytes) {
  if (const auto size = memory_.size() + bytes.size(); !file_ && size <= most_) {
    try {
      if (size > memory_.capacity()) memory_.reserve(std::min(most_, std::max<std::size_t>(2 * size, 1024)));
      memory_.insert(memory_.end(), bytes.begin(), bytes.end());
      return;
    } catch (const EngineError& error) {
      if (error.code() != ErrorCode::ResourceLimit) throw;
    }
  }
  if (!memory_.empty()) {
    WriteToFile(memory_);
    std::pmr::vector<std::byte>(memory_.get_allocator()).swap(memory_);
  }
  WriteToFile(bytes);
}

void IndexSpool::WriteToFile(std::span<const std::byte> bytes) {
  if (!file_) {
    file_.reset(std::tmpfile());
    if (!file_) IOError("create Parquet index spool");
    std::setbuf(file_.get(), nullptr);
  }
  if (std::fwrite(bytes.data(), 1, bytes.size(), file_.get()) != bytes.size())
    IOError("write Parquet index spool");
}

void IndexSpool::CopyTo(WriteFile& out) {
  if (!memory_.empty()) out.Write(memory_);
  if (!file_) return;
  if (std::fseek(file_.get(), 0, SEEK_SET)) IOError("rewind Parquet index spool");
  std::array<std::byte, 8192> buffer;
  while (auto n = std::fread(buffer.data(), 1, buffer.size(), file_.get()))
    out.Write(std::span(buffer).first(n));
  if (std::ferror(file_.get())) IOError("read Parquet index spool");
  file_.reset();
}
}  // namespace quixote::detail::parquet_write
