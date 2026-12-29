// SPDX-License-Identifier: MIT
#pragma once

// Resolution of docs/design/csv.md: the two pass-1 runs of each chunk, taken in file order, give each chunk its start
// state and first row, and the first fault of the input with its row number. A row belongs to the chunk it starts in;
// a row that goes on into later chunks is measured and counted here, once it ends.

#include "csv/tokenizer.h"
#include <algorithm>
#include <limits>
#include <optional>

namespace quixote::detail::csv {

// What pass 2 of a chunk needs.
struct ChunkStart {
  Start start = Start::kRow;
  // Whether a row starts in the chunk, at which offset, and its number in the input.
  bool has_row = false;
  uint64_t offset = 0;
  uint64_t row = 0;
};

class Resolver {
 public:
  explicit Resolver(const Dialect& dialect) : dialect_(dialect) {}

  // The runs of the chunk bytes[begin, end), from Start::kRow and from Start::kQuoted. `last` says that the chunk
  // ends the input, so its runs ran with at_eof.
  ChunkStart Add(uint64_t begin, uint64_t end, const RunResult& from_row, const RunResult& from_quoted, bool last) {
    ChunkStart chunk{state_, false, 0, rows_};
    if (failed()) return chunk;
    const RunResult& run = state_ == Start::kQuoted ? from_quoted : from_row;
    if (state_ == Start::kQuoted) {
      // The row open since an earlier chunk. One that runs on without a terminator fails at the byte that makes it
      // longer than the limit, unless another fault of its own comes first.
      constexpr uint64_t never = std::numeric_limits<uint64_t>::max();
      const bool own_fault = run.fault.problem != Problem::kNone && !run.row_ended;
      const uint64_t fault_at = !own_fault ? never : run.fault.problem == Problem::kUnterminated ? end : run.fault.offset;
      const uint64_t open_until = run.row_ended ? run.head_end : last ? end : end - 1;
      const uint64_t too_long_at =
          dialect_.max_line_size > never - open_start_ - 1 ? never : open_start_ + dialect_.max_line_size + 1;
      if (too_long_at <= open_until && too_long_at <= fault_at) {
        fault_ = {Problem::kLineTooLong, open_start_, rows_, 0};
        return chunk;
      }
      if (own_fault) {
        fault_ = run.fault;
        fault_.row = rows_;
        if (run.fault.problem == Problem::kUnterminated && !run.open_quote_here) fault_.offset = open_quote_;
        return chunk;
      }
      open_fields_ += run.head_fields - 1;
      if (run.row_ended) {
        if (dialect_.strict && dialect_.columns && open_fields_ > dialect_.columns) {
          fault_ = {Problem::kTooManyFields, open_start_, rows_, open_fields_};
          return chunk;
        }
        ++rows_;
        chunk.has_row = run.first_row_end < end;
        chunk.offset = run.first_row_end;
        chunk.row = rows_;
      }
    } else {
      chunk.has_row = begin < end;
      chunk.offset = begin;
    }
    if (run.fault.problem != Problem::kNone) {
      fault_ = run.fault;
      fault_.row += rows_;
      return chunk;
    }
    rows_ += run.rows;
    if (run.end == Start::kQuoted && (state_ == Start::kRow || run.row_ended)) {
      open_start_ = run.tail_start;
      open_fields_ = run.tail_fields;
    }
    // A row open since an earlier chunk may close its quoted field and open another one here.
    if (run.end == Start::kQuoted && run.open_quote_here) open_quote_ = run.open_quote;
    state_ = run.end;
    return chunk;
  }

  bool failed() const { return fault_.problem != Problem::kNone; }
  // The first fault in file order, with the number of its row in the input.
  const Fault& fault() const { return fault_; }
  // Rows that ended in the chunks added so far.
  uint64_t rows() const { return rows_; }
  // The state after the chunks added so far.
  Start state() const { return state_; }

 private:
  Dialect dialect_;
  Start state_ = Start::kRow;
  uint64_t rows_ = 0;
  // The row open at the end of the last chunk: where it starts, its fields counting the open one, and the quote that
  // opened its open field.
  uint64_t open_start_ = 0;
  uint64_t open_fields_ = 0;
  uint64_t open_quote_ = 0;
  Fault fault_;
};

// The quote that is open when a row that starts at `row_start` gets more than max_line_size bytes, if one is: for the
// message of kLineTooLong. Runs the machine over that row once more, which only an error does.
inline std::optional<uint64_t> QuoteOpenAtLimit(std::span<const char> bytes, uint64_t row_start, const Dialect& dialect) {
  const uint64_t at = std::min<uint64_t>(bytes.size(), row_start + dialect.max_line_size + 1);
  Dialect unlimited = dialect;
  unlimited.max_line_size = std::numeric_limits<uint64_t>::max();
  CountOnly none;
  const auto run = Run(bytes.first(at), row_start, at, Start::kRow, unlimited, none);
  if (run.end == Start::kQuoted && run.open_quote_here && run.tail_fields) return run.open_quote;
  return std::nullopt;
}

}  // namespace quixote::detail::csv
