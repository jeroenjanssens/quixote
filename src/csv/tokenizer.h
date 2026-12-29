// SPDX-License-Identifier: MIT
#pragma once

// The CSV state machine of docs/design/csv.md, as a scalar reference. Pass 1 counts the rows of a chunk from one start
// state; pass 2 hands the fields of its rows to a consumer. Both run this one machine, so they agree by construction.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace quixote::detail::csv {

struct Dialect {
  char delimiter = ',';
  char quote = '"';
  // Equal to quote: a quote in a quoted field is written twice. Otherwise this byte takes the next one literally.
  char escape = '"';
  char comment = 0;
  bool has_comment = false;
  // Text after a closing quote is an error, and so is a row with more fields than columns.
  bool strict = true;
  // 0 when not known yet, as while sniffing. With 1, a blank line is a row with an empty field.
  uint32_t columns = 0;
  uint64_t max_line_size = uint64_t{64} << 20;
};

// The two states that can follow a line-terminator byte.
enum class Start : uint8_t { kRow, kQuoted };

enum class Problem : uint8_t { kNone, kTextAfterQuote, kTooManyFields, kLineTooLong, kUnterminated };

struct Fault {
  Problem problem = Problem::kNone;
  // The byte that is wrong: the text after a quote, the start of the row, or the quote that is never closed.
  uint64_t offset = 0;
  // Rows that ended in the run before the faulty one.
  uint64_t row = 0;
  // Of kTooManyFields: how many the row has.
  uint64_t fields = 0;
};

// What a field's bytes need before they are its value.
enum FieldFlags : uint8_t {
  kFieldPlain = 0,
  // The bytes are those between the quotes.
  kFieldQuoted = 1,
  // They contain escapes to take out.
  kFieldEscaped = 2,
  // Lenient text after a closing quote: the bytes run from the opening quote to the end of the field.
  kFieldMixed = 4,
};

struct RunResult {
  // The state at the end of the run, when it ends right after a line-terminator byte.
  Start end = Start::kRow;
  // Rows that ended in the run. Comment lines, skipped blank lines and a row open at the start are not counted.
  uint64_t rows = 0;
  // Offset just past the terminator of the first and of the last row that ended, or the start when none did. A row
  // open at the start counts here: pass 2 of the chunk starts at first_row_end.
  uint64_t first_row_end = 0;
  uint64_t last_row_end = 0;
  bool row_ended = false;
  // Fields that the row open at the start (Start::kQuoted) has in this run, counting the open one: all of them if it
  // ends here, else as many as there are up to the end.
  uint64_t head_fields = 0;
  // Where the terminator of that row is, if it ends here.
  uint64_t head_end = 0;
  // Fields of the row still open at the end, counting the open one, and the offset where it started.
  uint64_t tail_fields = 0;
  uint64_t tail_start = 0;
  // The quote that opened the field still open at the end, if that is in this run.
  uint64_t open_quote = 0;
  bool open_quote_here = false;
  Fault fault;
};

// Takes nothing: pass 1.
struct CountOnly {
  static constexpr bool kEmits = false;
  void Field(uint64_t, uint64_t, uint8_t) {}
  void EndRow() {}
};

namespace machine {
enum State : uint8_t {
  kRowStart,
  kFieldStart,
  kSpaces,
  kUnquoted,
  kQuoted,
  kQuoteInQuoted,
  kEscape,
  kAfterClose,
  kCr,
  kComment
};
}

// Runs the machine over bytes[begin, end) from `start`. With `finish_row`, a row still open at `end` goes on to its
// end, or to the end of `bytes`. With `at_eof`, the end of `bytes` is the end of the input: a row without a final
// terminator ends there, and an open quote is an error. A run stops at its first fault, because nothing after one is
// ever read, and after `row_limit` rows, at the start of the next one.
template <class Out>
RunResult Run(std::span<const char> bytes, uint64_t begin, uint64_t end, Start start, const Dialect& dialect, Out& out,
              bool finish_row = false, bool at_eof = false, uint64_t row_limit = UINT64_MAX) {
  using namespace machine;
  RunResult result;
  result.first_row_end = result.last_row_end = result.tail_start = begin;
  const char* data = bytes.data();
  const uint64_t size = bytes.size();
  const char delimiter = dialect.delimiter, quote = dialect.quote, escape = dialect.escape;
  const bool doubled = escape == quote;
  const uint64_t columns = dialect.columns;
  State state = start == Start::kQuoted ? kQuoted : kRowStart;
  // The row open at the start began in an earlier run.
  bool head = start == Start::kQuoted;
  uint64_t fields = 0;  // fields of the current row that have ended
  uint64_t row_start = begin;
  uint64_t field_begin = begin;
  uint64_t close_at = begin;  // the quote that closed the current field
  uint8_t flags = head ? kFieldQuoted : kFieldPlain;
  uint64_t quote_at = begin;
  bool quote_here = false;
  bool too_many = false;

  auto fail = [&](Problem problem, uint64_t offset) {
    result.fault = {problem, offset, result.rows, problem == Problem::kTooManyFields ? fields : 0};
  };
  auto field = [&](uint64_t field_end) {
    if (!head && columns && fields >= columns) {
      too_many = too_many || dialect.strict;
      ++fields;
      return;
    }
    if constexpr (Out::kEmits) {
      if (!head) out.Field(field_begin, field_end, flags);
    }
    ++fields;
  };
  // Ends the row whose terminator starts at `at`; the next row starts at `next`. False on a fault.
  auto end_row = [&](uint64_t at, uint64_t next) {
    if (head) {
      result.head_fields = fields;
      result.head_end = at;
      head = false;
    } else {
      if (too_many) {
        fail(Problem::kTooManyFields, row_start);
        return false;
      }
      if constexpr (Out::kEmits) out.EndRow();
      ++result.rows;
    }
    if (!result.row_ended) result.first_row_end = next;
    result.row_ended = true;
    result.last_row_end = next;
    fields = 0;
    row_start = next;
    return true;
  };
  // A line with nothing on it. In a file of one column it is a row with an empty field; otherwise it is skipped.
  auto blank = [&](uint64_t at, uint64_t next) {
    if (columns == 1) {
      field_begin = at;
      flags = kFieldPlain;
      field(at);
      return end_row(at, next);
    }
    row_start = next;
    return true;
  };
  auto quoted = [&](uint64_t at) {
    field_begin = at + 1;
    flags = kFieldQuoted;
    quote_at = at;
    quote_here = true;
  };

  uint64_t i = begin;
  const uint64_t limit = finish_row ? size : end;
  for (; i < limit; ++i) {
    if ((i >= end || result.rows >= row_limit) && (state == kRowStart || state == kCr)) {
      // A \r\n that ends the last row of the run: the next row starts after the \n.
      if (state == kCr && data[i] == '\n') {
        if (result.first_row_end == i) result.first_row_end = i + 1;
        if (result.last_row_end == i) result.last_row_end = i + 1;
      }
      break;
    }
    // A row, a comment, or a quote that never closes, fails once it has more than max_line_size bytes, before the run
    // reads on.
    // The row that was open at the start is measured by whoever knows where it began.
    if (i - row_start > dialect.max_line_size && !head && state != kRowStart && state != kCr) {
      fail(Problem::kLineTooLong, row_start);
      result.open_quote = quote_at;
      result.open_quote_here = quote_here && (state == kQuoted || state == kEscape);
      goto done;
    }
    const char c = data[i];
    switch (state) {
      case kCr:
        state = kRowStart;
        if (c == '\n') {
          // The terminator is \r\n: the next row starts after the \n.
          if (result.last_row_end == i) result.last_row_end = i + 1;
          if (result.row_ended && result.first_row_end == i) result.first_row_end = i + 1;
          row_start = i + 1;
          continue;
        }
        [[fallthrough]];
      case kRowStart:
        if (dialect.has_comment && c == dialect.comment) {
          // A comment line is bounded by max_line_size as a row is, so that a chunk boundary is never further away.
          row_start = i;
          state = kComment;
          continue;
        }
        row_start = i;
        if (c == '\n' || c == '\r') {
          if (!blank(i, i + 1)) goto done;
          state = c == '\r' ? kCr : kRowStart;
          continue;
        }
        [[fallthrough]];
      case kFieldStart:
        field_begin = i;
        flags = kFieldPlain;
        if (c == delimiter) {
          field(i);
          state = kFieldStart;
        } else if (c == '\n' || c == '\r') {
          field(i);
          if (!end_row(i, i + 1)) goto done;
          state = c == '\r' ? kCr : kRowStart;
        } else if (c == quote) {
          quoted(i);
          state = kQuoted;
        } else if (c == ' ' || c == '\t') {
          state = kSpaces;
        } else {
          state = kUnquoted;
        }
        continue;
      case kSpaces:
        if (c == delimiter) {
          field(i);
          state = kFieldStart;
        } else if (c == '\n' || c == '\r') {
          field(i);
          if (!end_row(i, i + 1)) goto done;
          state = c == '\r' ? kCr : kRowStart;
        } else if (c == quote) {
          quoted(i);
          state = kQuoted;
        } else if (c != ' ' && c != '\t') {
          state = kUnquoted;
        }
        continue;
      case kUnquoted:
        if (c == delimiter) {
          field(i);
          state = kFieldStart;
        } else if (c == '\n' || c == '\r') {
          field(i);
          if (!end_row(i, i + 1)) goto done;
          state = c == '\r' ? kCr : kRowStart;
        }
        continue;
      case kQuoted:
        if (c == quote) {
          close_at = i;
          state = doubled ? kQuoteInQuoted : kAfterClose;
        } else if (!doubled && c == escape) {
          flags |= kFieldEscaped;
          state = kEscape;
        }
        continue;
      case kEscape:
        state = kQuoted;
        continue;
      case kQuoteInQuoted:
        if (c == quote) {
          flags |= kFieldEscaped;
          state = kQuoted;
          continue;
        }
        [[fallthrough]];
      case kAfterClose:
        if (c == delimiter) {
          field(close_at);
          state = kFieldStart;
        } else if (c == '\n' || c == '\r') {
          field(close_at);
          if (!end_row(i, i + 1)) goto done;
          state = c == '\r' ? kCr : kRowStart;
        } else if (c == ' ' || c == '\t') {
          state = kAfterClose;
        } else if (dialect.strict) {
          fail(Problem::kTextAfterQuote, i);
          goto done;
        } else {
          // The field runs from its opening quote. Decoding takes the quoted part, then the rest as it is.
          if (quote_here) field_begin = quote_at;
          flags = quote_here ? kFieldMixed : (kFieldMixed | kFieldQuoted);
          state = kUnquoted;
        }
        continue;
      case kComment:
        if (c == '\n' || c == '\r') {
          row_start = i + 1;
          state = c == '\r' ? kCr : kRowStart;
        }
        continue;
    }
  }
  if (at_eof && i >= size) {
    if (i - row_start > dialect.max_line_size && !head && state != kRowStart && state != kCr) {
      fail(Problem::kLineTooLong, row_start);
      result.open_quote = quote_at;
      result.open_quote_here = quote_here && (state == kQuoted || state == kEscape);
      goto done;
    }
    // The end of the input ends an open row.
    switch (state) {
      case kQuoted:
      case kEscape:
        fail(Problem::kUnterminated, quote_here ? quote_at : begin);
        result.open_quote = quote_at;
        result.open_quote_here = quote_here;
        goto done;
      case kFieldStart:
        // The input ends right after a delimiter: the last field is empty.
        field_begin = i;
        flags = kFieldPlain;
        field(i);
        if (!end_row(i, i)) goto done;
        break;
      case kSpaces:
      case kUnquoted:
        field(i);
        if (!end_row(i, i)) goto done;
        break;
      case kQuoteInQuoted:
      case kAfterClose:
        field(close_at);
        if (!end_row(i, i)) goto done;
        break;
      case kRowStart:
      case kCr:
      case kComment:
        break;
    }
    state = kRowStart;
  }
done:
  result.end = state == kQuoted || state == kEscape ? Start::kQuoted : Start::kRow;
  if (result.fault.problem == Problem::kNone && state != kRowStart && state != kCr && state != kComment) {
    result.tail_fields = fields + 1;
    result.tail_start = head ? begin : row_start;
    result.open_quote = quote_at;
    result.open_quote_here = quote_here;
    if (head) result.head_fields = fields + 1;
  }
  return result;
}

// The value of a field, in `scratch` when its bytes need changes.
std::string_view Decode(std::span<const char> bytes, uint64_t begin, uint64_t end, uint8_t flags,
                        const Dialect& dialect, std::string& scratch);

}  // namespace quixote::detail::csv
