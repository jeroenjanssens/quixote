// SPDX-License-Identifier: MIT
#include "csv/csv_scan.h"
#include "csv/resolve.h"
#include "csv/text.h"
#include "csv/values.h"
#include "memory.h"
#include "runtime.h"
#include "scan.h"
#include <quixote/error.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

namespace quixote::detail::csv {

Type TypeOf(CsvType type) {
  switch (type) {
    case CsvType::kBoolean: return Type::Boolean;
    case CsvType::kBigint: return Type::Int64;
    case CsvType::kDecimal: return Type::Decimal128(38, 0);
    case CsvType::kDouble: return Type::Float64;
    case CsvType::kDate: return Type::Date32;
    case CsvType::kTime: return Type::Time(TimeUnit::Micro);
    case CsvType::kTimestamp: return Type::Timestamp(TimeUnit::Micro);
    case CsvType::kTimestampNs: return Type::Timestamp(TimeUnit::Nano);
    case CsvType::kTimestampTz: return Type::Timestamp(TimeUnit::Micro, "UTC");
    case CsvType::kVarchar: return Type::Utf8;
  }
  return Type::Utf8;
}

namespace {

constexpr uint64_t kNone = std::numeric_limits<uint64_t>::max();
constexpr uint64_t kBatchRows = uint64_t{1} << 16;
constexpr uint64_t kReadStep = uint64_t{64} << 10;

// What the plan knows, shared by every scan of it.
struct Planned {
  std::shared_ptr<CsvInput> input;
  CsvOptions options;
  Sniffed sniffed;
  Schema schema;
  uint64_t chunk_bytes = 0;
  uint64_t chunks = 0;
  uint64_t size = 0;

  std::string Where() const { return "CSV file '" + input->path() + "'"; }
  // Where chunk k starts nominally; chunks counts as the end.
  uint64_t Nominal(uint64_t k) const {
    return k >= chunks ? size : sniffed.rows_start + k * chunk_bytes;
  }
};

// Line terminators in bytes, counted as the machine ends lines: \r\n once, a lone \r once.
uint64_t CountLines(const char* data, uint64_t size) {
  uint64_t lines = 0;
  for (uint64_t i = 0; i < size; ++i) {
    const char c = data[i];
    lines += c == '\n' || (c == '\r' && (i + 1 >= size || data[i + 1] != '\n'));
  }
  return lines;
}

void Shift(RunResult& run, uint64_t base) {
  run.first_row_end += base;
  run.last_row_end += base;
  run.head_end += base;
  run.tail_start += base;
  run.open_quote += base;
  run.fault.offset += base;
}

struct Chunk {
  std::atomic<bool> tokenized{false};
  std::atomic<bool> done{false};  // pass 2 has converted what it will
  uint64_t begin = 0, end = 0;    // absolute
  Buffer bytes;                   // [begin, end)
  RunResult runs[2];              // from Start::kRow and Start::kQuoted, absolute
  uint64_t lines = 0;
  // Set by resolution.
  ChunkStart start;
  uint64_t first_line = 0;
  const char* data() const { return reinterpret_cast<const char*>(bytes.data()); }
};

// One field of a row in a batch, relative to the bytes it was read from.
struct FieldRef {
  uint64_t begin = 0, end = 0;
  uint8_t flags = 0;
  bool present = false;
};

class State final : public ScanState {
 public:
  State(std::shared_ptr<const Planned> plan, std::shared_ptr<QueryBudget> budget, const ScanProjection& projection,
        size_t contexts)
      : plan_(std::move(plan)), budget_(std::move(budget)), filtering_(projection.filtering),
        filters_(projection.filters), outputs_(projection.outputs), end_row_(projection.end_row),
        chunks_(std::make_unique<Chunk[]>(plan_->chunks)), contexts_(contexts), resolver_(plan_->sniffed.dialect),
        line_base_(plan_->sniffed.first_line) {
    // The columns to convert, each once, and where each slot of the projection finds its column.
    const size_t columns = plan_->schema.fields.size();
    slot_of_.assign(columns, kNone);
    auto want = [&](size_t column) {
      if (slot_of_[column] == kNone) {
        slot_of_[column] = wanted_.size();
        wanted_.push_back(column);
      }
    };
    for (size_t column : filters_) want(column);
    for (size_t column : outputs_) want(column);
    plan_->input->CheckUnchanged();
  }

  void CallerMayStop() override { caller_may_stop_ = true; }

  bool HasToRest(const QueryState&, size_t index) const override {
    const auto& c = contexts_[index];
    if (c.reading) return false;
    if (c.holding != kNone && !TailBlocked(c)) return false;
    if (c.claimed != kNone) return false;
    if (CanTake() || CanClaim()) return false;
    if (Throwable()) return false;
    if (c.holding == kNone && AllTaken()) return false;
    return true;
  }

  // Exact or nothing: a context that holds no chunk may take any one, or none, so it cannot say.
  std::optional<uint64_t> NextOrdinal(size_t index) const override {
    const auto& c = contexts_[index];
    if (c.holding != kNone) return chunks_[c.holding].start.row + c.rows_done;
    if (c.claimed == kNone && !c.reading && AllTaken() && error_row_.load(std::memory_order_acquire) == kNone)
      return no_more_rows;
    return std::nullopt;
  }

  ScanResult Next(QueryState& query, size_t index, uint64_t max_rows, ScanWork&) override {
    auto& c = contexts_[index];
    if (c.reading) {
      c.reading = false;
      FinishRead(c);
    }
    if (c.claimed != kNone) {
      // Pass 1 of the chunk it read: a bounded piece of work.
      Tokenize(query, c.claimed);
      c.claimed = kNone;
      return {ScanStatus::Yield, {}, 0, 0};
    }
    for (;;) {
      if (Throwable()) Throw();
      if (c.holding != kNone) {
        if (auto result = Convert(query, c, max_rows)) return *result;
        if (c.holding != kNone) break;  // waiting for its last row to be verified
        continue;
      }
      if (TryTake(c)) continue;
      break;
    }
    if (CanClaim()) {
      const uint64_t k = claimed_.fetch_add(1, std::memory_order_acq_rel);
      if (k < plan_->chunks) {
        if (k + 1 == plan_->chunks) query.Wake();
        StartRead(query, index, k);
        return {ScanStatus::Waiting, {}, 0, 0};
      }
    }
    if (c.holding == kNone && AllTaken() && error_row_.load(std::memory_order_acquire) == kNone)
      return {ScanStatus::Finished, {}, 0, 0};
    return {ScanStatus::Waiting, {}, 0, 0};
  }

  std::optional<std::span<const Column>> BorrowOutput(size_t index, uint32_t) override { return Outputs(index); }
  ScanOutput Hydrate(size_t index, uint32_t rows, std::span<const uint32_t> selection) override {
    return {Outputs(index), selection.size() == rows};
  }

 private:
  struct alignas(64) Context {
    bool reading = false;
    uint64_t claimed = kNone;  // read, waiting for pass 1
    MutableBuffer read_buffer;
    uint64_t read_from = 0;    // absolute offset of read_buffer's first byte
    uint64_t holding = kNone;  // the chunk it converts
    uint64_t at = 0;           // where its next row starts, relative to the chunk
    uint64_t rows_done = 0;
    bool tail_done = false;
    bool waiting_tail = false;  // counted in tail_waiters_
    std::string tail_bytes;     // a row that continues past its chunk, read again
    // The fields of a batch: rows * wanted_.size(), and for each row where it starts and how many fields it has.
    std::vector<FieldRef> fields;
    std::vector<uint64_t> row_begin;
    std::vector<uint32_t> row_fields;
    std::string scratch;
    std::vector<Column> columns;  // by slot of wanted_
    std::vector<Column> filters, outputs;
  };

  // --- Claiming and reading ---------------------------------------------------------------------------------------

  bool AllTaken() const { return take_.load(std::memory_order_acquire) >= plan_->chunks || PastEnd(); }

  bool PastEnd() const {
    // The next chunk to take starts at or after the rows the consumer wants.
    const uint64_t take = take_.load(std::memory_order_acquire);
    if (end_row_ == kNone || take >= resolved_.load(std::memory_order_acquire)) return false;
    return chunks_[take].start.row >= end_row_;
  }

  bool CanClaim() const {
    const uint64_t claimed = claimed_.load(std::memory_order_acquire);
    if (claimed >= plan_->chunks || resolver_failed_.load(std::memory_order_acquire)) return false;
    const uint64_t resolved = resolved_.load(std::memory_order_acquire);
    const uint64_t released = released_.load(std::memory_order_acquire);
    const uint64_t rows = rows_resolved_.load(std::memory_order_acquire);
    if (end_row_ != kNone && rows >= end_row_ && claimed > 0) return false;
    // The next chunk to be resolved gives way through any limit when nothing resolved is left to convert, or when a
    // converter waits for it to verify a row that continues into it.
    const bool needed = claimed == resolved && (released >= resolved || tail_waiters_.load(std::memory_order_acquire));
    if (needed) return true;
    uint64_t bound = 2 * contexts_.size();
    if (end_row_ != kNone) {
      // One chunk first; then about as many as the remaining rows need.
      if (resolved == 0) return claimed == 0;
      const uint64_t per_chunk = std::max<uint64_t>(1, rows / resolved);
      const uint64_t more = (end_row_ - std::min(end_row_, rows) + per_chunk - 1) / per_chunk;
      bound = std::min(bound, std::max<uint64_t>(1, more));
      return claimed - resolved < bound && claimed - released < 2 * contexts_.size();
    }
    if (caller_may_stop_) bound = std::min(bound, stream_limit_.load(std::memory_order_acquire));
    return claimed - released < bound;
  }

  void StartRead(QueryState& query, size_t index, uint64_t k) {
    auto& c = contexts_[index];
    c.claimed = k;
    c.reading = true;
    query.StartIO(index, [this, &c, k] { Read(c, k); });
  }

  // Finds where chunk k starts and ends, and reads its bytes. A boundary is right after \n, or after a \r that no \n
  // follows. The end is the first boundary at or after the next chunk's nominal start; the start, the first at or
  // after its own, unless that is past the end.
  void Read(Context& c, uint64_t k) {
    const auto& plan = *plan_;
    const uint64_t nominal_begin = plan.Nominal(k), nominal_end = plan.Nominal(k + 1);
    const uint64_t from = k == 0 ? nominal_begin : nominal_begin - 1;
    uint64_t want = std::min(plan.size, nominal_end + kReadStep) - from;
    std::string scratch;
    for (;;) {
      scratch.resize(want);
      plan.input->Read(from, {scratch.data(), want});
      const uint64_t have_end = from + want;
      auto at = [&](uint64_t offset) { return scratch[offset - from]; };
      auto boundary = [&](uint64_t p) {
        if (p >= plan.size) return true;
        if (p <= plan.sniffed.rows_start) return p == plan.sniffed.rows_start;
        const char before = at(p - 1);
        return before == '\n' || (before == '\r' && at(p) != '\n');
      };
      // Needs the byte at p to decide p, unless p is the end.
      auto find = [&](uint64_t p, uint64_t& out) {
        for (; p < have_end || p == plan.size; ++p) {
          if (p >= plan.size) return out = plan.size, true;
          if (p + 1 > have_end) return false;
          if (boundary(p)) return out = p, true;
        }
        return false;
      };
      uint64_t end = 0;
      const bool found = k + 1 >= plan.chunks ? (end = plan.size, true) : find(nominal_end, end);
      if (!found) {
        if (have_end >= plan.size) {
          end = plan.size;
        } else {
          want = std::min(plan.size - from, want + std::max(want, kReadStep));
          continue;
        }
      }
      uint64_t begin = 0;
      if (k == 0) {
        begin = nominal_begin;
      } else if (!find(nominal_begin, begin) || begin > end) {
        begin = end;
      }
      auto buffer = MutableBuffer::Allocate(budget_, std::max<uint64_t>(end - begin, 1));
      if (end > begin) std::memcpy(buffer.data(), scratch.data() + (begin - from), end - begin);
      auto& chunk = chunks_[k];
      chunk.begin = begin;
      chunk.end = end;
      c.read_buffer = std::move(buffer);
      c.read_from = begin;
      return;
    }
  }

  void FinishRead(Context& c) {
    auto& chunk = chunks_[c.claimed];
    chunk.bytes = std::move(c.read_buffer).Freeze();
  }

  // --- Pass 1 and resolution ------------------------------------------------------------------------------------

  void Tokenize(QueryState& query, uint64_t k) {
    auto& chunk = chunks_[k];
    const bool last = chunk.end == plan_->size;  // a later chunk can be empty
    const uint64_t length = chunk.end - chunk.begin;
    std::span<const char> bytes(chunk.data(), length);
    CountOnly none;
    for (int s = 0; s < 2; ++s) {
      chunk.runs[s] = Run(bytes, 0, length, s ? Start::kQuoted : Start::kRow, plan_->sniffed.dialect, none, false, last);
      Shift(chunk.runs[s], chunk.begin);
    }
    chunk.lines = CountLines(chunk.data(), length);
    chunk.tokenized.store(true, std::memory_order_seq_cst);
    Resolve(query);
  }

  // One context at a time resolves; none waits for that. See docs/design/csv.md.
  void Resolve(QueryState& query) {
    for (;;) {
      if (resolving_.exchange(true, std::memory_order_seq_cst)) return;
      uint64_t r = resolved_.load(std::memory_order_relaxed);
      bool advanced = false;
      while (r < plan_->chunks && !resolver_.failed() && chunks_[r].tokenized.load(std::memory_order_seq_cst)) {
        auto& chunk = chunks_[r];
        chunk.first_line = line_base_;
        chunk.start = resolver_.Add(chunk.begin, chunk.end, chunk.runs[0], chunk.runs[1], chunk.end == plan_->size);
        if (resolver_.failed()) {
          // The rows before the fault are delivered; the error follows them.
          RecordFault(r);
          rows_resolved_.store(resolver_.fault().row, std::memory_order_release);
          resolved_.store(r + 1, std::memory_order_release);
          resolver_failed_.store(true, std::memory_order_release);
          advanced = true;
          break;
        }
        line_base_ += chunk.lines;
        ++r;
        rows_resolved_.store(resolver_.rows(), std::memory_order_release);
        resolved_.store(r, std::memory_order_release);
        advanced = true;
      }
      resolving_.store(false, std::memory_order_seq_cst);
      if (advanced) query.Wake();
      const uint64_t next = resolved_.load(std::memory_order_seq_cst);
      if (resolver_.failed() || next >= plan_->chunks || !chunks_[next].tokenized.load(std::memory_order_seq_cst)) return;
    }
  }

  // The number of the line that an absolute offset is on. Only for chunks that are still held.
  uint64_t LineOf(uint64_t offset, uint64_t upto) const {
    for (uint64_t k = upto + 1; k-- > 0;) {
      const auto& chunk = chunks_[k];
      if (offset >= chunk.begin && (offset < chunk.end || k == upto))
        return chunk.first_line + CountLines(chunk.data(), std::min(offset, chunk.end) - chunk.begin);
    }
    return plan_->sniffed.first_line;
  }

  void RecordFault(uint64_t r) {
    const Fault& fault = resolver_.fault();
    const auto& sniffed = plan_->sniffed;
    const uint64_t line = LineOf(fault.offset, r);
    std::string what;
    switch (fault.problem) {
      case Problem::kTooManyFields:
        what = "line " + std::to_string(line) + " has " + std::to_string(fault.fields) + " fields, but the header has " +
               std::to_string(sniffed.dialect.columns) + "; strict_mode=false drops the extra fields";
        break;
      case Problem::kTextAfterQuote:
        what = "line " + std::to_string(line) +
               ": text after the closing quote of a field; strict_mode=false keeps it, and escape='\\\\' reads "
               "backslash escapes";
        break;
      case Problem::kUnterminated:
        what = "the quote that opens on line " + std::to_string(line) + " is never closed";
        break;
      case Problem::kLineTooLong:
        what = "line " + std::to_string(line) + " is longer than " + std::to_string(sniffed.dialect.max_line_size) +
               " bytes, perhaps because a quote is not closed; max_line_size allows more";
        break;
      case Problem::kNone:
        return;
    }
    RecordError(fault.row, what);
  }

  // --- Errors in file order -------------------------------------------------------------------------------------

  void RecordError(uint64_t row, std::string what) {
    if (row >= end_row_) return;
    std::lock_guard lock(error_mutex_);
    if (row < error_row_.load(std::memory_order_relaxed)) {
      error_message_ = plan_->Where() + ": " + what;
      error_row_.store(row, std::memory_order_release);
    }
  }

  // Every row before the first error has been converted.
  bool Throwable() const {
    const uint64_t row = error_row_.load(std::memory_order_acquire);
    if (row == kNone) return false;
    const uint64_t converted = converted_.load(std::memory_order_acquire);
    const uint64_t resolved = resolved_.load(std::memory_order_acquire);
    // The rows before the first one that starts in the frontier chunk, or before every resolved row, are converted.
    const uint64_t rows = converted < resolved ? chunks_[converted].start.row : rows_resolved_.load(std::memory_order_acquire);
    return row <= rows;
  }

  [[noreturn]] void Throw() {
    std::lock_guard lock(error_mutex_);
    throw EngineError(ErrorCode::Invalid, error_message_);
  }

  // --- Pass 2 -----------------------------------------------------------------------------------------------------

  // Whether chunk `take` is resolved and has rows that the consumer may get.
  bool Takeable(uint64_t take) const {
    if (take >= resolved_.load(std::memory_order_acquire)) return false;
    const auto& start = chunks_[take].start;
    if (end_row_ != kNone && start.row >= end_row_) return false;
    return start.row < error_row_.load(std::memory_order_acquire) || !start.has_row;
  }

  bool CanTake() const { return Takeable(take_.load(std::memory_order_acquire)); }

  bool TryTake(Context& c) {
    uint64_t take = take_.load(std::memory_order_acquire);
    for (;;) {
      // The chunk that the exchange claims is the one that was checked.
      if (!Takeable(take)) return false;
      if (take_.compare_exchange_weak(take, take + 1, std::memory_order_acq_rel)) {
        c.holding = take;
        const auto& chunk = chunks_[take];
        c.at = chunk.start.has_row ? chunk.start.offset - chunk.begin : chunk.end - chunk.begin;
        c.rows_done = 0;
        c.tail_done = false;
        return true;
      }
    }
  }

  // The row still open at the end of the chunk, if any: its number. It is converted only once resolution has counted
  // it as ended, which proves it has no fault.
  std::optional<uint64_t> TailRow(const Chunk& chunk) const {
    const RunResult& run = chunk.runs[chunk.start.start == Start::kQuoted];
    if (run.end != Start::kQuoted || !(chunk.start.start == Start::kRow || run.row_ended)) return std::nullopt;
    return chunk.start.row + run.rows;
  }

  bool TailBlocked(const Context& c) const {
    const auto& chunk = chunks_[c.holding];
    if (c.at < chunk.end - chunk.begin || c.tail_done) return false;
    const auto tail = TailRow(chunk);
    if (!tail) return false;
    return rows_resolved_.load(std::memory_order_acquire) <= *tail && error_row_.load(std::memory_order_acquire) > *tail;
  }

  void Release(QueryState& query, Context& c) {
    auto& chunk = chunks_[c.holding];
    chunk.bytes = Buffer();
    chunk.done.store(true, std::memory_order_seq_cst);
    c.holding = kNone;
    released_.fetch_add(1, std::memory_order_acq_rel);
    if (caller_may_stop_) {
      uint64_t limit = stream_limit_.load(std::memory_order_relaxed);
      while (limit < 2 * contexts_.size() &&
             !stream_limit_.compare_exchange_weak(limit, limit * 2, std::memory_order_acq_rel)) {
      }
    }
    // Advance the converted frontier over every chunk that is done.
    for (;;) {
      uint64_t f = converted_.load(std::memory_order_acquire);
      if (f >= resolved_.load(std::memory_order_acquire) || !chunks_[f].done.load(std::memory_order_seq_cst)) break;
      converted_.compare_exchange_weak(f, f + 1, std::memory_order_acq_rel);
    }
    query.Wake();
  }

  // Converts the next batch of the chunk it holds. Nothing when the chunk is finished (and released) or waits for its
  // last row to be verified.
  std::optional<ScanResult> Convert(QueryState& query, Context& c, uint64_t max_rows) {
    auto& chunk = chunks_[c.holding];
    const uint64_t length = chunk.end - chunk.begin;
    const uint64_t first_row = chunk.start.row + c.rows_done;
    uint64_t limit = std::min({max_rows, kBatchRows});
    limit = std::min(limit, std::min(end_row_, error_row_.load(std::memory_order_acquire)) -
                                std::min(first_row, std::min(end_row_, error_row_.load(std::memory_order_acquire))));
    if (limit == 0) {
      Release(query, c);
      return std::nullopt;
    }
    if (c.at >= length) {
      // The rows that start here are done, but for one that continues into later chunks.
      const auto tail = TailRow(chunk);
      if (!tail || c.tail_done) {
        Release(query, c);
        return std::nullopt;
      }
      if (rows_resolved_.load(std::memory_order_acquire) <= *tail) {
        if (error_row_.load(std::memory_order_acquire) <= *tail) {
          StopWaitingTail(c);
          Release(query, c);
          return std::nullopt;
        }
        if (!c.waiting_tail) {
          c.waiting_tail = true;
          tail_waiters_.fetch_add(1, std::memory_order_acq_rel);
        }
        return std::nullopt;
      }
      return ConvertTail(query, c, *tail);
    }
    const bool last = chunk.end == plan_->size;
    std::span<const char> bytes(chunk.data(), length);
    // Lines before the batch, which only an error needs.
    return ConvertRows(query, c, bytes, c.at, length, last, limit, first_row, kNone);
  }

  void StopWaitingTail(Context& c) {
    if (c.waiting_tail) {
      c.waiting_tail = false;
      tail_waiters_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }

  std::optional<ScanResult> ConvertTail(QueryState& query, Context& c, uint64_t row) {
    auto& chunk = chunks_[c.holding];
    StopWaitingTail(c);
    // The row starts in this chunk and ends in a later one, whose bytes this context reads again from the input.
    const RunResult& run = chunk.runs[chunk.start.start == Start::kQuoted];
    const uint64_t row_start = run.tail_start;
    const uint64_t most = plan_->sniffed.dialect.max_line_size;
    uint64_t want = std::min(plan_->size - row_start, chunk.end - row_start + kReadStep);
    for (;;) {
      c.tail_bytes.resize(want);
      plan_->input->Read(row_start, {c.tail_bytes.data(), want});
      const bool eof = row_start + want >= plan_->size;
      CountOnly none;
      const auto r = Run(std::span<const char>(c.tail_bytes.data(), want), 0, 1, Start::kRow, plan_->sniffed.dialect,
                         none, true, eof, 1);
      if (r.row_ended || eof || want > most + 2) break;
      want = std::min(plan_->size - row_start, want * 2);
    }
    c.tail_done = true;
    const bool eof = row_start + c.tail_bytes.size() >= plan_->size;
    std::span<const char> bytes(c.tail_bytes.data(), c.tail_bytes.size());
    // Lines before the row: those of the chunk up to it.
    const uint64_t line_base = chunk.first_line + CountLines(chunk.data(), row_start - chunk.begin);
    return ConvertRows(query, c, bytes, 0, 1, eof, 1, row, line_base);
  }

  // Tokenizes up to `limit` rows of bytes[at, end) and converts them. `line_base` is the number of the line at
  // bytes[0], or kNone for the chunk's own bytes.
  std::optional<ScanResult> ConvertRows(QueryState& query, Context& c, std::span<const char> bytes, uint64_t at,
                                        uint64_t end, bool eof, uint64_t limit, uint64_t first_row, uint64_t line_base);

  // Fills a column of the batch; returns the first row whose value does not fit, or rows.
  uint64_t Fill(Context& c, std::span<const char> bytes, size_t slot, uint64_t rows, std::string& error,
                const std::function<uint64_t(uint64_t)>& line_at);

  std::span<const Column> Outputs(size_t index) const { return contexts_[index].outputs; }

  const std::shared_ptr<const Planned> plan_;
  const std::shared_ptr<QueryBudget> budget_;
  const bool filtering_;
  const std::vector<size_t> filters_, outputs_;
  const uint64_t end_row_;
  std::vector<size_t> wanted_;   // schema columns to convert
  std::vector<size_t> slot_of_;  // schema column -> index in wanted_, or kNone
  std::unique_ptr<Chunk[]> chunks_;
  std::vector<Context> contexts_;

  std::atomic<uint64_t> claimed_{0}, resolved_{0}, take_{0}, released_{0}, converted_{0};
  std::atomic<uint64_t> rows_resolved_{0};
  std::atomic<bool> resolving_{false}, resolver_failed_{false};
  Resolver resolver_;     // only the context that holds resolving_
  uint64_t line_base_ = 0;  // likewise: the line where the next chunk to resolve starts

  std::atomic<uint64_t> error_row_{kNone};
  std::mutex error_mutex_;  // only on the path of an error
  std::string error_message_;

  std::atomic<uint64_t> tail_waiters_{0};
  std::atomic<uint64_t> stream_limit_{1};
  bool caller_may_stop_ = false;
};

// The fields of a batch, for the columns that the scan converts.
struct Collect {
  static constexpr bool kEmits = true;
  const std::vector<size_t>& slot_of;
  size_t wanted;
  std::vector<FieldRef>& fields;
  std::vector<uint64_t>& row_begin;
  std::vector<uint32_t>& row_fields;
  uint64_t column = 0;
  bool open = false;
  void Field(uint64_t begin, uint64_t end, uint8_t flags) {
    if (!open) {
      open = true;
      fields.resize(fields.size() + wanted);
      row_begin.push_back(begin);
    }
    if (column < slot_of.size() && slot_of[column] != kNone)
      fields[fields.size() - wanted + slot_of[column]] = {begin, end, flags, true};
    ++column;
  }
  void EndRow() {
    if (!open) {
      fields.resize(fields.size() + wanted);
      row_begin.push_back(0);
    }
    row_fields.push_back(static_cast<uint32_t>(column));
    column = 0;
    open = false;
  }
};

std::optional<ScanResult> State::ConvertRows(QueryState& query, Context& c, std::span<const char> bytes, uint64_t at,
                                             uint64_t end, bool eof, uint64_t limit, uint64_t first_row,
                                             uint64_t line_base) {
  const auto& plan = *plan_;
  const size_t wanted = wanted_.size();
  c.fields.clear();
  c.row_begin.clear();
  c.row_fields.clear();
  Collect collect{slot_of_, wanted, c.fields, c.row_begin, c.row_fields};
  const bool tail = line_base != kNone;
  const auto run = Run(bytes, at, end, Start::kRow, plan.sniffed.dialect, collect, tail, eof, limit);
  uint64_t rows = c.row_fields.size();
  c.fields.resize(rows * wanted);
  c.row_begin.resize(rows);
  if (!tail) c.at = run.row_ended ? run.last_row_end : end;
  auto& chunk = chunks_[c.holding];
  auto line_at = [&](uint64_t offset) {
    return tail ? line_base + CountLines(bytes.data(), offset) : chunk.first_line + CountLines(chunk.data(), offset);
  };
  // A short row, when NULLs may not pad it.
  if (!plan.options.null_padding) {
    for (uint64_t r = 0; r < rows; ++r)
      if (c.row_fields[r] < plan.sniffed.dialect.columns) {
        RecordError(first_row + r, "line " + std::to_string(line_at(c.row_begin[r])) + " has " +
                                       std::to_string(c.row_fields[r]) + " fields, but the header has " +
                                       std::to_string(plan.sniffed.dialect.columns) + "; null_padding=true reads it");
        rows = r;
        break;
      }
  }
  c.columns.resize(wanted);
  std::string error;
  for (size_t slot = 0; slot < wanted && rows; ++slot) {
    const uint64_t good = Fill(c, bytes, slot, rows, error, line_at);
    if (good < rows) {
      RecordError(first_row + good, error);
      rows = good;
    }
  }
  if (rows < c.row_fields.size()) {
    // An error ends what this chunk delivers.
    c.at = chunk.end - chunk.begin;
    c.tail_done = true;
  }
  if (rows == 0) {
    if (c.at >= chunk.end - chunk.begin && (c.tail_done || !TailRow(chunk))) {
      Release(query, c);
      return std::nullopt;
    }
    // Only the start of a row that goes on past the chunk, or lines without rows: the run moved on, so go on too.
    return Convert(query, c, limit);
  }
  c.rows_done += rows;
  c.filters.clear();
  c.outputs.clear();
  for (size_t column : filters_) c.filters.push_back(c.columns[slot_of_[column]]);
  for (size_t column : outputs_) c.outputs.push_back(c.columns[slot_of_[column]]);
  return ScanResult{ScanStatus::Ready, filtering_ ? std::span<const Column>(c.filters) : std::span<const Column>(c.outputs),
                    rows, first_row};
}

uint64_t State::Fill(Context& c, std::span<const char> bytes, size_t slot, uint64_t rows, std::string& error,
                     const std::function<uint64_t(uint64_t)>& line_at) {
  const auto& plan = *plan_;
  const size_t wanted = wanted_.size();
  const size_t column = wanted_[slot];
  const CsvType type = plan.sniffed.types[column];
  const auto& dialect = plan.sniffed.dialect;
  const auto& options = plan.options;
  auto validity = MutableBuffer::Allocate(budget_, (rows + 7) / 8);
  auto* valid = reinterpret_cast<uint8_t*>(validity.data());
  std::memset(valid, 0, (rows + 7) / 8);
  uint64_t nulls = 0;
  auto field_at = [&](uint64_t r) -> const FieldRef& { return c.fields[r * wanted + slot]; };
  // The raw text of a field, and whether it is NULL in this column.
  auto text_of = [&](const FieldRef& field, bool& null) -> std::string_view {
    if (!field.present) {
      null = true;
      return {};
    }
    const std::string_view raw = Decode(bytes, field.begin, field.end, field.flags, dialect, c.scratch);
    null = IsNullField(raw, (field.flags & kFieldQuoted) != 0, type, options);
    return raw;
  };
  auto fail = [&](uint64_t r, std::string_view raw) {
    const auto& name = plan.schema.fields[column].name;
    error = "line " + std::to_string(line_at(field_at(r).begin)) + ", column " + name + ": '" + std::string(raw) +
            "' is not a " + TypeName(type) + "; types={'" + name + "': 'VARCHAR'} reads the column as text";
  };
  uint64_t good = rows;
  Buffer values, offsets;
  auto fixed = [&]<typename T>(auto parse) {
    auto buffer = MutableBuffer::Allocate(budget_, std::max<uint64_t>(rows, 1) * sizeof(T));
    auto* out = reinterpret_cast<T*>(buffer.data());
    for (uint64_t r = 0; r < rows; ++r) {
      bool null;
      const auto raw = text_of(field_at(r), null);
      if (null) {
        out[r] = T{};
        ++nulls;
        continue;
      }
      if (!parse(TrimSpaces(raw), out[r])) {
        fail(r, raw);
        good = r;
        break;
      }
      valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
    }
    values = std::move(buffer).Freeze();
  };
  switch (type) {
    case CsvType::kBoolean: {
      auto buffer = MutableBuffer::Allocate(budget_, (rows + 7) / 8);
      auto* bits = reinterpret_cast<uint8_t*>(buffer.data());
      std::memset(bits, 0, (rows + 7) / 8);
      for (uint64_t r = 0; r < rows; ++r) {
        bool null, flag = false;
        const auto raw = text_of(field_at(r), null);
        if (null) {
          ++nulls;
          continue;
        }
        if (!ParseBoolean(TrimSpaces(raw), flag)) {
          fail(r, raw);
          good = r;
          break;
        }
        valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
        if (flag) bits[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
      }
      values = std::move(buffer).Freeze();
      break;
    }
    case CsvType::kBigint:
      fixed.operator()<int64_t>([](std::string_view text, int64_t& out) { return ParseBigint(text, out); });
      break;
    case CsvType::kDecimal:
      fixed.operator()<__int128>([](std::string_view text, __int128& out) { return ParseDecimal38(text, out); });
      break;
    case CsvType::kDouble:
      fixed.operator()<double>([](std::string_view text, double& out) {
        NumberShape shape;
        return ParseDouble(text, out, &shape) && !shape.inexact_integer;
      });
      break;
    case CsvType::kDate:
      fixed.operator()<int32_t>([](std::string_view text, int32_t& out) { return ParseDate(text, out); });
      break;
    case CsvType::kTime:
      fixed.operator()<int64_t>([](std::string_view text, int64_t& out) {
        Clock clock;
        if (!ParseTime(text, clock) || clock.digits > 6) return false;
        out = clock.nanos / 1000;
        return true;
      });
      break;
    case CsvType::kTimestamp:
    case CsvType::kTimestampTz: {
      const bool zoned = type == CsvType::kTimestampTz;
      fixed.operator()<int64_t>([zoned](std::string_view text, int64_t& out) {
        Stamp stamp;
        return ParseStamp(text, stamp) && stamp.zoned == zoned && StampMicros(stamp, out);
      });
      break;
    }
    case CsvType::kTimestampNs:
      fixed.operator()<int64_t>([](std::string_view text, int64_t& out) {
        Stamp stamp;
        return ParseStamp(text, stamp) && !stamp.zoned && StampNanos(stamp, out);
      });
      break;
    case CsvType::kVarchar: {
      auto offset_buffer = MutableBuffer::Allocate(budget_, (rows + 1) * sizeof(int32_t));
      auto* offs = reinterpret_cast<int32_t*>(offset_buffer.data());
      std::string text;
      offs[0] = 0;
      for (uint64_t r = 0; r < rows; ++r) {
        bool null;
        const auto raw = text_of(field_at(r), null);
        if (null) {
          ++nulls;
        } else {
          if (options.latin1) {
            AppendLatin1AsUtf8(raw, text);
          } else if (!IsValidUtf8(raw)) {
            error = "line " + std::to_string(line_at(field_at(r).begin)) + ": invalid UTF-8 in column " +
                    plan.schema.fields[column].name + "; encoding='latin-1' reads Latin-1 text";
            good = r;
            offs[r + 1] = static_cast<int32_t>(text.size());
            break;
          } else {
            text.append(raw);
          }
          valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
        }
        if (text.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
          throw EngineError(ErrorCode::ResourceLimit, plan.Where() + ": a batch has more than 2 GiB of text");
        offs[r + 1] = static_cast<int32_t>(text.size());
      }
      for (uint64_t r = good; r < rows; ++r) offs[r + 1] = static_cast<int32_t>(text.size());
      auto bytes_buffer = MutableBuffer::Allocate(budget_, std::max<size_t>(text.size(), 1));
      std::memcpy(bytes_buffer.data(), text.data(), text.size());
      values = std::move(bytes_buffer).Freeze();
      offsets = std::move(offset_buffer).Freeze();
      break;
    }
  }
  Buffer valid_buffer = nulls || good < rows ? std::move(validity).Freeze() : Buffer();
  c.columns[slot] = Column(std::move(values), std::move(valid_buffer), 0, 0, std::move(offsets));
  return good;
}

class Plan final : public ScanPlan {
 public:
  explicit Plan(std::shared_ptr<const Planned> planned) : planned_(std::move(planned)) {}
  const Schema& schema() const override { return planned_->schema; }
  const char* ProfileName() const override { return "CsvScan"; }
  bool KeepsOrderWithin(uint64_t) const override { return false; }
  std::unique_ptr<ScanState> Open(std::shared_ptr<QueryBudget> budget, const ScanProjection& projection, size_t contexts,
                                  std::span<const ScanKeyFilter>) const override {
    return std::make_unique<State>(planned_, std::move(budget), projection, contexts);
  }

 private:
  std::shared_ptr<const Planned> planned_;
};

}  // namespace

std::shared_ptr<ScanPlan> MakeCsvScan(std::shared_ptr<CsvInput> input, const CsvOptions& options,
                                      CsvScanSettings settings) {
  auto planned = std::make_shared<Planned>();
  planned->input = std::move(input);
  planned->options = options;
  planned->size = planned->input->size();
  const uint64_t sample_size = std::min(planned->size, options.sample_bytes);
  std::string sample(sample_size, '\0');
  planned->input->Read(0, {sample.data(), sample.size()});
  planned->sniffed = Sniff({sample.data(), sample.size()}, sample_size == planned->size, options,
                           "CSV file '" + planned->input->path() + "'");
  for (size_t c = 0; c < planned->sniffed.names.size(); ++c)
    planned->schema.fields.push_back({planned->sniffed.names[c], TypeOf(planned->sniffed.types[c]), true, {}});
  planned->chunk_bytes = std::max<uint64_t>(settings.chunk_bytes, 1);
  const uint64_t rows_start = planned->sniffed.rows_start;
  planned->chunks =
      rows_start >= planned->size ? 0 : (planned->size - rows_start + planned->chunk_bytes - 1) / planned->chunk_bytes;
  return std::make_shared<Plan>(std::move(planned));
}

}  // namespace quixote::detail::csv
