// SPDX-License-Identifier: MIT
#include "csv/csv_scan.h"
#include "csv/resolve.h"
#include "csv/text.h"
#include "csv/values.h"
#include "file_error.h"
#include "kernels.h"
#include "memory.h"
#include "runtime.h"
#include "scan.h"
#include <quixote/error.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <limits>
#include <memory_resource>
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
// A value of this size or less is copied as this many bytes, in one instruction.
constexpr uint64_t kShortCopy = 16;
constexpr uint64_t kReadStep = uint64_t{64} << 10;
// A chunk of a file, and the index of a batch's fields, stay in the cache of a core: with larger ones, many threads wait
// for memory. Input read in order has one reader at a time, which hands over fewer and larger chunks.
constexpr uint64_t kFileChunkBytes = uint64_t{512} << 10, kOrderedChunkBytes = uint64_t{8} << 20;
constexpr uint64_t kIndexBytes = uint64_t{256} << 10;
// The table of a file's chunks is made at once. This many take about 13 MB; a file of more than 16 GiB has larger chunks.
constexpr uint64_t kMostChunks = 32767;

// What the plan knows, shared by every scan of it.
struct Planned {
  std::shared_ptr<CsvInput> input;
  CsvOptions options;
  Sniffed sniffed;
  Schema schema;
  uint64_t chunk_bytes = 0;
  uint64_t chunks = 0;  // of input read at any offset
  uint64_t size = 0;    // of input read at any offset
  bool in_order = false;

  std::string Where() const { return "CSV file '" + input->path() + "'"; }
  // Where chunk k starts nominally; chunks counts as the end.
  uint64_t Nominal(uint64_t k) const {
    return k >= chunks ? size : sniffed.rows_start + k * chunk_bytes;
  }
};

// a + b, or the largest number if that is more: max_line_size may be that.
uint64_t SaturatingAdd(uint64_t a, uint64_t b) {
  constexpr uint64_t most = std::numeric_limits<uint64_t>::max();
  return a > most - b ? most : a + b;
}

// Line terminators in bytes, counted as the machine ends lines: \r\n once, a lone \r once.
uint64_t CountLines(const char* data, uint64_t size) {
  if (!size) return 0;
  uint64_t lines = data[size - 1] == '\n' || data[size - 1] == '\r';
  // Counts in bytes, which a compiler does many at a time, and adds them up before a byte can overflow.
  for (uint64_t i = 0; i + 1 < size;) {
    const uint64_t stop = std::min(size - 1, i + 255);
    uint8_t some = 0;
    for (; i < stop; ++i)
      some = static_cast<uint8_t>(some + ((data[i] == '\n') | ((data[i] == '\r') & (data[i + 1] != '\n'))));
    lines += some;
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
  bool last = false;              // ends at the end of the input
  // No line starts in its nominal range, so it is empty. Resolution says where it is: at the end of the one before it.
  bool hollow = false;
  // [begin, end), until pass 2 gives the chunk back. Of input read in order, until every chunk before it is given back
  // too: a row that starts in an earlier chunk is read from here.
  Buffer bytes;
  RunResult runs[2];              // from Start::kRow and Start::kQuoted, absolute
  uint64_t lines = 0;
  // Of each run, lines before its open row and before its open quote, counted in the chunk. Resolution needs them
  // after the chunk's bytes may be gone.
  uint64_t tail_lines[2] = {0, 0}, quote_lines[2] = {0, 0};
  // Set by resolution.
  ChunkStart start;
  uint64_t first_line = 0;
  const char* data() const { return reinterpret_cast<const char*>(bytes.data()); }
  const RunResult& chosen() const { return runs[start.start == Start::kQuoted]; }
};

// Chunks by number. Each stays where it is as more are added, so that contexts use them without a lock. Only the context
// that reads a chunk adds it, after those before it.
class ChunkTable {
 public:
  ChunkTable() = default;
  ChunkTable(const ChunkTable&) = delete;
  ChunkTable& operator=(const ChunkTable&) = delete;
  ~ChunkTable() {
    for (auto& segment : segments_) delete[] segment.load(std::memory_order_relaxed);
  }
  Chunk& operator[](uint64_t k) const {
    const auto [s, i] = Place(k);
    return segments_[s].load(std::memory_order_acquire)[i];
  }
  // Makes chunks [0, count) exist.
  void Reserve(uint64_t count) {
    for (unsigned s = 0; count && s < segments_.size() && (uint64_t{1} << s) - 1 < count; ++s)
      if (!segments_[s].load(std::memory_order_relaxed))
        segments_[s].store(new Chunk[uint64_t{1} << s], std::memory_order_release);
  }

 private:
  // Segment s holds chunks [2^s - 1, 2^(s + 1) - 1).
  static std::pair<unsigned, uint64_t> Place(uint64_t k) {
    const unsigned s = static_cast<unsigned>(std::bit_width(k + 1)) - 1;
    return {s, k + 1 - (uint64_t{1} << s)};
  }
  std::array<std::atomic<Chunk*>, 64> segments_{};
};

// One field of a row in a batch, relative to the bytes it was read from.
struct FieldRef {
  uint64_t begin = 0;
  uint64_t rest = 0;  // its size, whether the row has it, and its flags
  static constexpr uint64_t kPresent = 8;
  static FieldRef Of(uint64_t begin, uint64_t end, uint8_t flags) { return {begin, (end - begin) << 4 | kPresent | flags}; }
  uint64_t size() const { return rest >> 4; }
  uint64_t end() const { return begin + size(); }
  uint8_t flags() const { return rest & 7; }
  bool present() const { return rest & kPresent; }
};

template <class T>
using PmrVector = std::pmr::vector<T>;

class State final : public ScanState {
 public:
  State(std::shared_ptr<const Planned> plan, std::shared_ptr<QueryBudget> budget, const ScanProjection& projection,
        size_t contexts)
      : plan_(std::move(plan)), budget_(std::move(budget)), resource_(std::make_shared<BudgetResource>(budget_)),
        filtering_(projection.filtering), filters_(projection.filters), outputs_(projection.outputs),
        end_row_(projection.end_row), resolver_(plan_->sniffed.dialect), line_base_(plan_->sniffed.first_line) {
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
    filter_slots_ = filtering_ ? wanted_.size() : 0;
    for (size_t column : outputs_) want(column);
    // A count needs no field: the rows that pass 1 counted are enough, unless short rows are errors.
    counts_only_ = wanted_.empty() && plan_->options.null_padding;
    batch_rows_ = std::clamp<uint64_t>(kIndexBytes / (sizeof(FieldRef) * std::max<size_t>(wanted_.size(), 1)),
                                       256, kBatchRows);
    contexts_.reserve(contexts);
    for (size_t i = 0; i < contexts; ++i) contexts_.emplace_back(resource_.get());
    if (plan_->in_order) {
      // How many chunks there are is known once the last one is read.
      total_.store(kNone, std::memory_order_relaxed);
      reader_ = plan_->input->Start();
      next_begin_ = plan_->sniffed.rows_start;
      return;
    }
    total_.store(plan_->chunks, std::memory_order_relaxed);
    chunks_.Reserve(plan_->chunks);
    exist_.store(plan_->chunks, std::memory_order_relaxed);
    plan_->input->CheckUnchanged();
  }

  void CallerMayStop() override { caller_may_stop_ = true; }

  // Nobody needs more rows: no chunk is claimed, and a read of input in order that waits for its writer ends.
  void RequestCancel() noexcept override {
    stopped_.store(true, std::memory_order_release);
    if (reader_) reader_->Stop();
  }

  bool HasToRest(const QueryState&, size_t index) const override {
    const auto& c = contexts_[index];
    if (c.reading) return false;
    if (c.holding != kNone && !TailBlocked(c)) return false;
    // One whose last row waits rests only once it counts among the waiters, which lets a context claim the chunk that
    // the row needs. A count can reach the end of its chunk without Next having seen that.
    if (c.holding != kNone && !c.waiting_tail) return false;
    if (c.claimed != kNone) return false;
    // Only a context that holds no chunk takes one. One whose last row waits rests even if the next chunk is ready.
    if ((c.holding == kNone && CanTake()) || CanClaim(claimed_.load(std::memory_order_acquire))) return false;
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

  ScanResult Next(QueryState& query, size_t index, uint64_t max_rows, ScanWork& work) override {
    auto& c = contexts_[index];
    if (c.reading) {
      c.reading = false;
      if (c.claimed != kNone) {
        auto& chunk = chunks_[c.claimed];
        chunk.bytes = std::move(c.read_buffer).Freeze().Slice(c.read_skip, c.read_size);
        if (plan_->in_order) {
          // The next chunk can be read now.
          if (chunk.last) total_.store(c.claimed + 1, std::memory_order_release);
          produced_.store(c.claimed + 1, std::memory_order_release);
          query.Wake();
        }
      } else {
        c.tail = std::move(c.read_buffer).Freeze().Slice(0, c.read_size);
      }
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
        if (auto result = Convert(query, index, max_rows, work)) return *result;
        if (c.reading) return {ScanStatus::Waiting, {}, 0, 0};  // reads a row that goes on past the chunk
        if (c.holding != kNone) break;                          // waits for that row to be verified
        continue;
      }
      if (TryTake(c)) continue;
      break;
    }
    if (const uint64_t k = TryClaim(); k != kNone) {
      if (k + 1 == Total()) query.Wake();
      StartRead(query, index, k);
      return {ScanStatus::Waiting, {}, 0, 0};
    }
    if (c.holding == kNone && AllTaken() && error_row_.load(std::memory_order_acquire) == kNone)
      return {ScanStatus::Finished, {}, 0, 0};
    return {ScanStatus::Waiting, {}, 0, 0};
  }

  std::optional<std::span<const Column>> BorrowOutput(size_t index, uint32_t) override {
    return std::span<const Column>(contexts_[index].outputs);
  }
  // Full columns. Of a batch that the scan selected itself, the rows that the filter dropped are NULL and were never
  // parsed.
  ScanOutput Hydrate(size_t index, uint32_t, std::span<const uint32_t>) override {
    return {std::span<const Column>(contexts_[index].outputs), false};
  }

 private:
  struct alignas(64) Context {
    explicit Context(std::pmr::memory_resource* resource)
        : fields(resource), row_begin(resource), row_fields(resource), selected(resource) {}
    bool reading = false;
    uint64_t claimed = kNone;  // read, waiting for pass 1
    MutableBuffer read_buffer;
    uint64_t read_skip = 0, read_size = 0;  // the part of read_buffer that is the chunk, or the row
    uint64_t holding = kNone;               // the chunk it converts
    uint64_t at = 0;                        // where its next row starts, relative to the chunk
    uint64_t rows_done = 0;
    bool tail_done = false;
    bool waiting_tail = false;  // counted in tail_waiters_
    Buffer tail;                // a row that goes on past its chunk, read again
    bool tail_eof = false;      // tail ends at the end of the input
    // The fields of the last batch: rows * wanted_.size(), and for each row where it starts and how many fields it
    // has. They stay until the next Next, for the outputs of a filtered batch.
    PmrVector<FieldRef> fields;
    PmrVector<uint64_t> row_begin;
    PmrVector<uint32_t> row_fields;
    PmrVector<uint8_t> selected;
    std::span<const char> batch_bytes;
    uint64_t batch_rows = 0, batch_first_row = 0;
    uint64_t batch_from = 0, batch_to = 0;  // the part of batch_bytes that has its rows
    std::optional<bool> batch_ascii;        // whether that is all ASCII, once somebody asked
    uint64_t batch_line_base = kNone;  // the line at batch_bytes[0], or kNone for the chunk's own bytes
    std::string scratch;
    std::vector<Column> columns;  // by slot of wanted_
    std::vector<Column> filters, outputs;
  };

  // --- Claiming and reading ---------------------------------------------------------------------------------------

  uint64_t Total() const { return total_.load(std::memory_order_acquire); }

  bool AllTaken() const { return take_.load(std::memory_order_acquire) >= Total() || PastEnd(); }

  bool PastEnd() const {
    // The next chunk to take starts at or after the rows the consumer wants.
    const uint64_t take = take_.load(std::memory_order_acquire);
    if (end_row_ == kNone || take >= resolved_.load(std::memory_order_acquire)) return false;
    return chunks_[take].start.row >= end_row_;
  }

  // Whether chunk `claimed` may be claimed now.
  bool CanClaim(uint64_t claimed) const {
    if (claimed >= Total() || resolver_failed_.load(std::memory_order_acquire) ||
        stopped_.load(std::memory_order_acquire))
      return false;
    // Input read in order is read one chunk at a time.
    if (plan_->in_order && claimed != produced_.load(std::memory_order_acquire)) return false;
    const uint64_t resolved = resolved_.load(std::memory_order_acquire);
    const uint64_t released = released_.load(std::memory_order_acquire);
    // The chunks whose bytes are held: of input read in order, those after the converted frontier.
    const uint64_t held_from = plan_->in_order ? converted_.load(std::memory_order_acquire) : released;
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
      return claimed - resolved < bound && claimed - held_from < 2 * contexts_.size();
    }
    if (caller_may_stop_) bound = std::min(bound, stream_limit_.load(std::memory_order_acquire));
    return claimed - held_from < bound;
  }

  // Claims the next chunk if the limits allow it: the exchange claims the chunk that was checked.
  uint64_t TryClaim() {
    uint64_t claimed = claimed_.load(std::memory_order_acquire);
    for (;;) {
      if (!CanClaim(claimed)) return kNone;
      if (claimed_.compare_exchange_weak(claimed, claimed + 1, std::memory_order_acq_rel)) return claimed;
    }
  }

  void StartRead(QueryState& query, size_t index, uint64_t k) {
    auto& c = contexts_[index];
    c.claimed = k;
    c.reading = true;
    if (plan_->in_order) {
      chunks_.Reserve(k + 1);
      exist_.store(k + 1, std::memory_order_release);
      query.StartIO(index, [this, &c, k] { ReadInOrder(c, k); });
      return;
    }
    query.StartIO(index, [this, &c, k] { Read(c, k); });
  }

  // Reads chunk k of input read in order, on an I/O thread: the bytes after the end of chunk k - 1, then more. It ends
  // as a chunk of a file does, at the first boundary at or after its nominal size, or a little past max_line_size.
  void ReadInOrder(Context& c, uint64_t k) {
    const auto& plan = *plan_;
    const uint64_t most = plan.sniffed.dialect.max_line_size;
    const uint64_t nominal = plan.chunk_bytes, cut = SaturatingAdd(nominal, SaturatingAdd(most, 2));
    if (k == 0) Skip(plan.sniffed.rows_start);
    // What a chunk usually needs, which the buffer grows to as the input lasts: no more than a short input needs.
    const uint64_t full = std::max<uint64_t>(carry_.size(), nominal) + std::min(nominal, kReadStep) + 1;
    uint64_t capacity = std::min(full, carry_.size() + kReadStep + 1);
    auto buffer = MutableBuffer::Allocate(budget_, capacity);
    char* bytes = reinterpret_cast<char*>(buffer.data());
    std::memcpy(bytes, carry_.data(), carry_.size());
    uint64_t have = carry_.size();
    auto fill = [&] {
      if (have == capacity) {
        capacity = capacity < full ? std::min(full, capacity * 2) : capacity * 2;
        auto bigger = MutableBuffer::Allocate(budget_, capacity);
        std::memcpy(bigger.data(), bytes, have);
        buffer = std::move(bigger);
        bytes = reinterpret_cast<char*>(buffer.data());
      }
      const uint64_t want = capacity - have;
      const uint64_t got = reader_->Read({bytes + have, want});
      have += got;
      if (got < want) ended_ = true;
    };
    if (!ended_) fill();
    uint64_t end = 0;
    for (uint64_t p = nominal;; ++p) {
      while (p >= have && !ended_) fill();  // the byte at p decides whether a \r before it ends a line
      if (p >= have) {
        end = have;
        break;
      }
      if (p >= cut) {
        end = cut;
        break;
      }
      const char before = bytes[p - 1];
      if (before == '\n' || (before == '\r' && bytes[p] != '\n')) {
        end = p;
        break;
      }
    }
    auto& chunk = chunks_[k];
    chunk.begin = next_begin_;
    chunk.end = next_begin_ + end;
    chunk.last = ended_ && end == have;
    next_begin_ = chunk.end;
    carry_.assign(bytes + end, have - end);
    c.read_buffer = std::move(buffer);
    c.read_skip = 0;
    c.read_size = end;
    if (chunk.last) plan.input->CheckUnchanged();
  }

  // Reads past the header of input read in order.
  void Skip(uint64_t bytes) {
    std::vector<char> scratch(std::min<uint64_t>(bytes, kReadStep));
    while (bytes && !ended_) {
      const uint64_t want = std::min<uint64_t>(bytes, scratch.size());
      const uint64_t got = reader_->Read({scratch.data(), want});
      bytes -= got;
      if (got < want) ended_ = true;
    }
  }

  // Finds where chunk k starts and ends, and reads its bytes, on an I/O thread. A boundary is right after \n, or after
  // a \r that no \n follows. Chunk k ends where chunk k + 1 starts: at the first boundary at or after its nominal start.
  // A boundary is never needed further than max_line_size past that: no line is longer, so a stretch without one
  // fails in that line, and the chunk is cut a little after where it does. A chunk that a line covers whole is empty, and
  // does not look for the end of that line: the chunk where it starts does.
  void Read(Context& c, uint64_t k) {
    const auto& plan = *plan_;
    const uint64_t most = plan.sniffed.dialect.max_line_size;
    const uint64_t nominal_begin = plan.Nominal(k), nominal_end = plan.Nominal(k + 1);
    const uint64_t from = k == 0 ? nominal_begin : nominal_begin - 1;
    // Where the search for chunk k + 1's start gives up.
    const uint64_t give_up = nominal_end + std::min(most, plan.size) + 2;
    uint64_t want = std::min(plan.size, nominal_end + kReadStep) - from;
    for (;;) {
      auto buffer = MutableBuffer::Allocate(budget_, std::max<uint64_t>(want, 1));
      char* bytes = reinterpret_cast<char*>(buffer.data());
      plan.input->Read(from, {bytes, want});
      const uint64_t have_end = from + want;
      auto boundary = [&](uint64_t p) {
        if (p >= plan.size) return true;
        if (p <= plan.sniffed.rows_start) return p == plan.sniffed.rows_start;
        const char before = bytes[p - 1 - from];
        return before == '\n' || (before == '\r' && bytes[p - from] != '\n');
      };
      if (k > 0 && k + 1 < plan.chunks && most >= nominal_end - nominal_begin) {
        uint64_t p = nominal_begin;
        while (p < nominal_end && !boundary(p)) ++p;
        if (p == nominal_end) {
          chunks_[k].hollow = true;
          c.read_buffer = MutableBuffer::Allocate(budget_, 1);
          c.read_skip = c.read_size = 0;
          plan.input->CheckUnchanged();
          return;
        }
      }
      // The start of the chunk whose nominal start is n: nothing if the bytes read do not decide it yet.
      auto start_of = [&](uint64_t n) -> std::optional<uint64_t> {
        if (n >= plan.size) return plan.size;
        const uint64_t cut = std::min(plan.size, n + std::min(most, plan.size) + 2);
        for (uint64_t p = n; p < cut; ++p) {
          if (p + 1 > have_end) return std::nullopt;  // needs the byte at p
          if (boundary(p)) return p;
        }
        return cut;
      };
      const auto end = k + 1 >= plan.chunks ? std::optional<uint64_t>(plan.size) : start_of(nominal_end);
      if (!end) {
        want = std::min(std::min(plan.size, give_up + 1) - from, want + std::max(want, kReadStep));
        continue;
      }
      uint64_t begin = nominal_begin;
      if (k > 0) {
        const auto found = start_of(nominal_begin);
        begin = found && *found <= *end ? *found : *end;
      }
      auto& chunk = chunks_[k];
      chunk.begin = begin;
      chunk.end = *end;
      chunk.last = *end == plan.size;
      c.read_buffer = std::move(buffer);
      c.read_skip = begin - from;
      c.read_size = *end - begin;
      // Every chunk used comes from the version of the file that was planned.
      plan.input->CheckUnchanged();
      return;
    }
  }

  // --- Pass 1 and resolution ------------------------------------------------------------------------------------

  void Tokenize(QueryState& query, uint64_t k) {
    auto& chunk = chunks_[k];
    const bool last = chunk.last;  // of a file, a later chunk can be empty
    const uint64_t length = chunk.end - chunk.begin;
    std::span<const char> bytes(chunk.data(), length);
    CountOnly none;
    for (int s = 0; s < 2; ++s) {
      auto& run = chunk.runs[s];
      run = Run(bytes, 0, length, s ? Start::kQuoted : Start::kRow, plan_->sniffed.dialect, none, false, last);
      if (run.end == Start::kQuoted) chunk.tail_lines[s] = CountLines(chunk.data(), std::min(run.tail_start, length));
      if (run.open_quote_here) chunk.quote_lines[s] = CountLines(chunk.data(), std::min(run.open_quote, length));
      Shift(run, chunk.begin);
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
      while (r < Total() && r < exist_.load(std::memory_order_acquire) && !resolver_.failed() &&
             chunks_[r].tokenized.load(std::memory_order_seq_cst)) {
        auto& chunk = chunks_[r];
        if (chunk.hollow) {
          chunk.begin = chunk.end = chunks_[r - 1].end;
          chunk.last = chunks_[r - 1].last;
          for (auto& run : chunk.runs) Shift(run, chunk.begin);
        }
        chunk.first_line = line_base_;
        const Start before = resolver_.state();
        chunk.start = resolver_.Add(chunk.begin, chunk.end, chunk.runs[0], chunk.runs[1], chunk.last);
        if (resolver_.failed()) {
          // The rows before the fault are delivered; the error follows them. The front moves before the count of
          // rows, so that Throwable never pairs the new count with the old front.
          RecordFault(r);
          resolved_.store(r + 1, std::memory_order_release);
          rows_resolved_.store(resolver_.fault().row, std::memory_order_release);
          resolver_failed_.store(true, std::memory_order_release);
          advanced = true;
          break;
        }
        // Where the open row and its open quote are, as the resolver tracks them, in lines.
        const int s = before == Start::kQuoted;
        const RunResult& run = chunk.runs[s];
        if (run.end == Start::kQuoted && (before == Start::kRow || run.row_ended))
          open_row_line_ = chunk.first_line + chunk.tail_lines[s];
        if (run.end == Start::kQuoted && run.open_quote_here) open_quote_line_ = chunk.first_line + chunk.quote_lines[s];
        line_base_ += chunk.lines;
        ++r;
        resolved_.store(r, std::memory_order_release);
        rows_resolved_.store(resolver_.rows(), std::memory_order_release);
        advanced = true;
      }
      const bool failed = resolver_.failed();  // read while this context still holds the flag
      resolving_.store(false, std::memory_order_seq_cst);
      if (advanced) query.Wake();
      const uint64_t next = resolved_.load(std::memory_order_seq_cst);
      if (failed || next >= Total() || next >= exist_.load(std::memory_order_acquire) ||
          !chunks_[next].tokenized.load(std::memory_order_seq_cst))
        return;
    }
  }

  void RecordFault(uint64_t r) {
    const Fault& fault = resolver_.fault();
    if (fault.row >= end_row_) return;
    const auto& sniffed = plan_->sniffed;
    // A fault in chunk r, whose bytes are there since no context can take it yet, or one at the open row or its open
    // quote, which earlier chunks hold and may have given back.
    const auto& chunk = chunks_[r];
    uint64_t line = 0;
    if (fault.offset >= chunk.begin && fault.offset <= chunk.end)
      line = chunk.first_line + CountLines(chunk.data(), fault.offset - chunk.begin);
    else
      line = fault.problem == Problem::kUnterminated ? open_quote_line_ : open_row_line_;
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
    // The row count first: seeing a new one guarantees seeing the front that was stored before it.
    const uint64_t resolved_rows = rows_resolved_.load(std::memory_order_acquire);
    const uint64_t converted = converted_.load(std::memory_order_acquire);
    const uint64_t resolved = resolved_.load(std::memory_order_acquire);
    // The rows before the first one that starts in the frontier chunk, or before every resolved row, are converted.
    const uint64_t rows = converted < resolved ? chunks_[converted].start.row : resolved_rows;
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
        c.at = chunk.start.has_row && !counts_only_ ? chunk.start.offset - chunk.begin : chunk.end - chunk.begin;
        c.rows_done = 0;
        c.tail_done = false;
        c.tail = Buffer();
        return true;
      }
    }
  }

  // The row still open at the end of the chunk, if any: its number. It is converted only once resolution has counted
  // it as ended, which proves it has no fault.
  std::optional<uint64_t> TailRow(const Chunk& chunk) const {
    const RunResult& run = chunk.chosen();
    if (run.end != Start::kQuoted || !(chunk.start.start == Start::kRow || run.row_ended)) return std::nullopt;
    return chunk.start.row + run.rows;
  }

  // Of a count: the rows that start in the chunk and end in it, which pass 1 counted.
  uint64_t CountedRows(const Chunk& chunk) const { return chunk.start.has_row ? chunk.chosen().rows : 0; }

  bool TailBlocked(const Context& c) const {
    const auto& chunk = chunks_[c.holding];
    if (c.at < chunk.end - chunk.begin || c.tail_done) return false;
    if (counts_only_ && c.rows_done < CountedRows(chunk)) return false;
    const auto tail = TailRow(chunk);
    if (!tail) return false;
    return rows_resolved_.load(std::memory_order_acquire) <= *tail && error_row_.load(std::memory_order_acquire) > *tail;
  }

  void Release(QueryState& query, Context& c) {
    auto& chunk = chunks_[c.holding];
    if (!plan_->in_order) chunk.bytes = Buffer();
    c.tail = Buffer();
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
      // No row that a later chunk converts starts in a chunk behind the frontier.
      if (converted_.compare_exchange_weak(f, f + 1, std::memory_order_acq_rel) && plan_->in_order)
        chunks_[f].bytes = Buffer();
    }
    query.Wake();
  }

  void StopWaitingTail(Context& c) {
    if (c.waiting_tail) {
      c.waiting_tail = false;
      tail_waiters_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }

  // Converts the next batch of the chunk it holds. Nothing when the chunk is finished (and given back), when it waits
  // for its last row to be verified, or when it reads that row.
  std::optional<ScanResult> Convert(QueryState& query, size_t index, uint64_t max_rows, ScanWork& work) {
    auto& c = contexts_[index];
    auto& chunk = chunks_[c.holding];
    const uint64_t length = chunk.end - chunk.begin;
    const uint64_t first_row = chunk.start.row + c.rows_done;
    const uint64_t stop = std::min(end_row_, error_row_.load(std::memory_order_acquire));
    const uint64_t limit = std::min({max_rows, batch_rows_, stop - std::min(first_row, stop)});
    if (limit == 0) {
      StopWaitingTail(c);
      Release(query, c);
      return std::nullopt;
    }
    if (counts_only_ && c.rows_done < CountedRows(chunk)) {
      // A count: rows without columns.
      const uint64_t rows = std::min(limit, CountedRows(chunk) - c.rows_done);
      c.rows_done += rows;
      c.filters.clear();
      c.outputs.clear();
      return ScanResult{ScanStatus::Ready, {}, rows, first_row};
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
      StopWaitingTail(c);
      if (counts_only_) {
        c.tail_done = true;
        c.rows_done += 1;
        c.filters.clear();
        c.outputs.clear();
        return ScanResult{ScanStatus::Ready, {}, 1, *tail};
      }
      if (!c.tail.size() && plan_->in_order) {
        GatherTail(c, chunk.chosen().tail_start);
      } else if (!c.tail.size()) {
        // Read the row again through the I/O pool; it is converted when the read is done.
        c.reading = true;
        const uint64_t row_start = chunk.chosen().tail_start;
        query.StartIO(index, [this, &c, row_start] { ReadTail(c, row_start); });
        return std::nullopt;
      }
      return ConvertTail(query, c, *tail, work);
    }
    const bool last = chunk.last;
    std::span<const char> bytes(chunk.data(), length);
    return ConvertRows(query, c, bytes, c.at, length, last, limit, first_row, kNone, max_rows, work);
  }

  // On an I/O thread: the bytes of the row that starts at row_start, to its end and a little more.
  void ReadTail(Context& c, uint64_t row_start) {
    const auto& plan = *plan_;
    const uint64_t most = plan.sniffed.dialect.max_line_size;
    const auto& chunk = chunks_[c.holding];
    uint64_t want = std::min(plan.size - row_start, chunk.end - row_start + kReadStep);
    for (;;) {
      auto buffer = MutableBuffer::Allocate(budget_, std::max<uint64_t>(want, 1));
      std::span<char> bytes(reinterpret_cast<char*>(buffer.data()), want);
      plan.input->Read(row_start, bytes);
      const bool eof = row_start + want >= plan.size;
      CountOnly none;
      const auto run = Run(std::span<const char>(bytes), 0, 1, Start::kRow, plan.sniffed.dialect, none, true, eof, 1);
      if (run.row_ended || eof || want > SaturatingAdd(most, 2)) {
        c.read_buffer = std::move(buffer);
        c.read_size = want;
        c.tail_eof = eof;
        plan.input->CheckUnchanged();
        return;
      }
      want = std::min(plan.size - row_start, want * 2);
    }
  }

  // Of input read in order: the bytes of the row that starts at row_start, from the chunks that hold them, to its end and
  // a little more, as ReadTail reads them from a file. Resolution proved that it ends, so the chunks to its end are
  // read, and kept until this chunk is given back.
  void GatherTail(Context& c, uint64_t row_start) {
    const auto& dialect = plan_->sniffed.dialect;
    const uint64_t most = dialect.max_line_size;
    uint64_t want = chunks_[c.holding].end - row_start + kReadStep;
    for (;;) {
      auto buffer = MutableBuffer::Allocate(budget_, want);
      char* out = reinterpret_cast<char*>(buffer.data());
      uint64_t size = 0;
      bool eof = false, exhausted = false;
      for (uint64_t j = c.holding, from = row_start; size < want;) {
        const auto& chunk = chunks_[j];
        const uint64_t n = std::min(want - size, chunk.end - from);
        std::memcpy(out + size, chunk.data() + (from - chunk.begin), n);
        size += n;
        from += n;
        if (from < chunk.end) break;
        if (chunk.last) {
          eof = true;
          break;
        }
        if (j + 1 >= exist_.load(std::memory_order_acquire) ||
            !chunks_[j + 1].tokenized.load(std::memory_order_seq_cst)) {
          exhausted = true;
          break;
        }
        from = chunks_[++j].begin;
      }
      CountOnly none;
      const auto run = Run(std::span<const char>(out, size), 0, 1, Start::kRow, dialect, none, true, eof, 1);
      if (run.row_ended || eof || exhausted || size > SaturatingAdd(most, 2)) {
        c.tail = std::move(buffer).Freeze().Slice(0, size);
        c.tail_eof = eof;
        return;
      }
      want *= 2;
    }
  }

  std::optional<ScanResult> ConvertTail(QueryState& query, Context& c, uint64_t row, ScanWork& work) {
    auto& chunk = chunks_[c.holding];
    const uint64_t row_start = chunk.chosen().tail_start;
    c.tail_done = true;
    const bool eof = c.tail_eof;
    std::span<const char> bytes(reinterpret_cast<const char*>(c.tail.data()), c.tail.size());
    // Lines before the row: those of the chunk up to it.
    const uint64_t line_base = chunk.first_line + chunk.tail_lines[chunk.start.start == Start::kQuoted];
    return ConvertRows(query, c, bytes, 0, 1, eof, 1, row, line_base, 1, work);
  }

  // Tokenizes up to `limit` rows of bytes[at, end) and converts them. `line_base` is the number of the line at
  // bytes[0], or kNone for the chunk's own bytes.
  std::optional<ScanResult> ConvertRows(QueryState& query, Context& c, std::span<const char> bytes, uint64_t at,
                                        uint64_t end, bool eof, uint64_t limit, uint64_t first_row, uint64_t line_base,
                                        uint64_t max_rows, ScanWork& work);

  uint64_t LineAt(const Context& c, uint64_t offset) const {
    if (c.batch_line_base != kNone) return c.batch_line_base + CountLines(c.batch_bytes.data(), offset);
    const auto& chunk = chunks_[c.holding];
    return chunk.first_line + CountLines(chunk.data(), offset);
  }

  // Whether the bytes of the batch's rows are all ASCII.
  static bool AsciiBatch(Context& c) {
    if (!c.batch_ascii) {
      uint8_t any = 0;
      const char* data = c.batch_bytes.data();
      for (uint64_t i = c.batch_from; i < c.batch_to; ++i) any |= static_cast<uint8_t>(data[i]);
      c.batch_ascii = any < 0x80;
    }
    return *c.batch_ascii;
  }

  // Fills slot `slot` of the batch, for the rows that `selected` marks, or all. Returns the first row whose value does
  // not fit, or the number of rows, with the error in `error`.
  uint64_t Fill(Context& c, size_t slot, std::span<const uint8_t> selected, std::string& error);


  const std::shared_ptr<const Planned> plan_;
  const std::shared_ptr<QueryBudget> budget_;
  const std::shared_ptr<BudgetResource> resource_;
  const bool filtering_;
  const std::vector<size_t> filters_, outputs_;
  const uint64_t end_row_;
  std::vector<size_t> wanted_;   // schema columns to convert: the filters' first
  std::vector<size_t> slot_of_;  // schema column -> index in wanted_, or kNone
  size_t filter_slots_ = 0;      // of a filtered scan, the slots that Next converts
  bool counts_only_ = false;
  uint64_t batch_rows_ = kBatchRows;
  ChunkTable chunks_;
  std::vector<Context> contexts_;
  std::atomic<uint64_t> total_{0};  // chunks, or kNone while input read in order has more
  std::atomic<uint64_t> exist_{0};  // chunks in chunks_
  // Of input read in order: the chunks read, and what only the context that reads the next one uses.
  std::atomic<uint64_t> produced_{0};
  std::atomic<bool> stopped_{false};
  std::unique_ptr<InOrderReader> reader_;
  std::string carry_;  // the bytes read after the end of the last chunk
  uint64_t next_begin_ = 0;
  bool ended_ = false;  // reader_ has given all its bytes

  std::atomic<uint64_t> claimed_{0}, resolved_{0}, take_{0}, released_{0}, converted_{0};
  std::atomic<uint64_t> rows_resolved_{0};
  std::atomic<bool> resolving_{false}, resolver_failed_{false};
  // Only the context that holds resolving_ uses these.
  Resolver resolver_;
  uint64_t line_base_ = 0;  // the line where the next chunk to resolve starts
  uint64_t open_row_line_ = 0, open_quote_line_ = 0;

  std::atomic<uint64_t> error_row_{kNone};
  std::mutex error_mutex_;  // only on the path of an error
  std::string error_message_;

  std::atomic<uint64_t> tail_waiters_{0};
  std::atomic<uint64_t> stream_limit_{1};
  bool caller_may_stop_ = false;
};

// The fields of a batch, for the columns that the scan converts. The arrays have room for all rows of the run.
struct Collect {
  static constexpr bool kEmits = true;
  const size_t* slot_of;
  size_t columns, wanted;
  FieldRef* row;
  uint64_t* row_begin;
  uint32_t* row_fields;
  uint64_t rows = 0;
  uint64_t column = 0;
  void Field(uint64_t begin, uint64_t end, uint8_t flags) {
    if (column == 0) row_begin[rows] = begin;
    if (column < columns && slot_of[column] != kNone) row[slot_of[column]] = FieldRef::Of(begin, end, flags);
    ++column;
  }
  void EndRow() {
    for (uint64_t c = column; c < columns; ++c)
      if (slot_of[c] != kNone) row[slot_of[c]] = {};
    row_fields[rows++] = static_cast<uint32_t>(column);
    row += wanted;
    column = 0;
  }
};

std::optional<ScanResult> State::ConvertRows(QueryState& query, Context& c, std::span<const char> bytes, uint64_t at,
                                             uint64_t end, bool eof, uint64_t limit, uint64_t first_row,
                                             uint64_t line_base, uint64_t max_rows, ScanWork& work) {
  const auto& plan = *plan_;
  const size_t wanted = wanted_.size();
  if (c.row_begin.size() < limit) {
    c.fields.resize(limit * wanted);
    c.row_begin.resize(limit);
    c.row_fields.resize(limit);
  }
  Collect collect{slot_of_.data(), slot_of_.size(), wanted, c.fields.data(), c.row_begin.data(), c.row_fields.data()};
  const bool tail = line_base != kNone;
  const auto run = Run(bytes, at, end, Start::kRow, plan.sniffed.dialect, collect, tail, eof, limit);
  if (tail && collect.rows != 1) {
    // Resolution proved that the row ends; read again, it does not.
    throw FileError(std::errc::io_error, "CSV file changed since planning", plan.input->path());
  }
  uint64_t rows = collect.rows;
  auto& chunk = chunks_[c.holding];
  if (!tail) c.at = run.row_ended ? run.last_row_end : end;
  c.batch_bytes = bytes;
  c.batch_line_base = line_base;
  c.batch_from = at;
  c.batch_to = run.row_ended ? run.last_row_end : at;
  c.batch_ascii.reset();
  // A short row, when NULLs may not pad it.
  if (!plan.options.null_padding) {
    for (uint64_t r = 0; r < rows; ++r)
      if (c.row_fields[r] < plan.sniffed.dialect.columns) {
        RecordError(first_row + r, "line " + std::to_string(LineAt(c, c.row_begin[r])) + " has " +
                                       std::to_string(c.row_fields[r]) + " fields, but the header has " +
                                       std::to_string(plan.sniffed.dialect.columns) + "; null_padding=true reads it");
        rows = r;
        break;
      }
  }
  c.batch_rows = rows;
  c.batch_first_row = first_row;
  c.columns.resize(wanted);
  // The filters first. Then, if the scan can evaluate the predicates itself, the outputs only of the rows that pass,
  // so that a bad value in a row that the filter drops is no error; otherwise every output.
  std::string error;
  auto fill = [&](size_t from, size_t to) {
    for (size_t slot = from; slot < to && rows; ++slot) {
      c.batch_rows = rows;
      const uint64_t good = Fill(c, slot, {}, error);
      if (good < rows) {
        RecordError(first_row + good, error);
        rows = good;
      }
    }
  };
  const bool selects = filtering_ && work.filter_plan && work.scratch && work.selection && work.runtime_filters.empty();
  fill(0, selects ? filter_slots_ : wanted);
  c.batch_rows = rows;
  std::optional<std::span<const uint32_t>> selection;
  if (selects && rows) {
    c.filters.clear();
    for (size_t column : filters_) c.filters.push_back(c.columns[slot_of_[column]]);
    auto selected = SelectRows(*work.scratch, *work.filter_plan, c.filters, 0, rows, *work.selection,
                               work.filter_profile);
    work.tested_rows = rows;
    c.selected.assign(rows, 0);
    for (uint32_t r : selected) c.selected[r] = 1;
    uint64_t first_bad = rows;
    for (size_t slot = filter_slots_; slot < wanted; ++slot) {
      const uint64_t good = Fill(c, slot, c.selected, error);
      if (good < first_bad) {
        first_bad = good;
        RecordError(first_row + good, error);
      }
    }
    // A bad value in a row that passes: the batch ends before it, and the error follows the rows before it.
    rows = first_bad;
    size_t kept = 0;
    while (kept < selected.size() && selected[kept] < rows) ++kept;
    selection = selected.first(kept);
  }
  c.batch_rows = rows;
  if (rows < collect.rows) {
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
    return Convert(query, static_cast<size_t>(&c - contexts_.data()), max_rows, work);
  }
  c.rows_done += rows;
  c.filters.clear();
  c.outputs.clear();
  for (size_t column : filters_) c.filters.push_back(c.columns[slot_of_[column]]);
  for (size_t column : outputs_) c.outputs.push_back(c.columns[slot_of_[column]]);
  ScanResult result{ScanStatus::Ready, filtering_ ? std::span<const Column>(c.filters) : std::span<const Column>(c.outputs),
                    rows, first_row};
  result.selection = selection;
  return result;
}

uint64_t State::Fill(Context& c, size_t slot, std::span<const uint8_t> selected, std::string& error) {
  const auto& plan = *plan_;
  const size_t wanted = wanted_.size();
  const size_t column = wanted_[slot];
  const CsvType type = plan.sniffed.types[column];
  const auto& dialect = plan.sniffed.dialect;
  const auto& options = plan.options;
  const uint64_t rows = c.batch_rows;
  const std::span<const char> bytes = c.batch_bytes;
  auto validity = MutableBuffer::Allocate(budget_, (rows + 7) / 8);
  auto* valid = reinterpret_cast<uint8_t*>(validity.data());
  std::memset(valid, 0, (rows + 7) / 8);
  uint64_t nulls = 0;
  auto field_at = [&](uint64_t r) -> const FieldRef& { return c.fields[r * wanted + slot]; };
  // The raw text of a field, and whether it is NULL in this column. A row that the filter dropped is NULL.
  auto text_of = [&](uint64_t r, bool& null) -> std::string_view {
    const FieldRef& field = field_at(r);
    if (!field.present() || (!selected.empty() && !selected[r])) {
      null = true;
      return {};
    }
    const std::string_view raw = field.flags() & (kFieldEscaped | kFieldMixed)
                                     ? Decode(bytes, field.begin, field.end(), field.flags(), dialect, c.scratch)
                                     : std::string_view(bytes.data() + field.begin, field.size());
    // Most values can be told from NULL by their first byte: NULL is empty, spaces, or a word that starts with an n.
    if (!options.nullstr && !raw.empty() && raw[0] > ' ' && (type == CsvType::kVarchar || (raw[0] | 0x20) != 'n')) {
      null = false;
      return raw;
    }
    null = IsNullField(raw, (field.flags() & kFieldQuoted) != 0, type, options);
    return raw;
  };
  auto fail = [&](uint64_t r, std::string_view raw) {
    const auto& name = plan.schema.fields[column].name;
    error = "line " + std::to_string(LineAt(c, field_at(r).begin)) + ", column " + name + ": '" + std::string(raw) +
            "' is not a " + TypeName(type) + "; types={'" + name + "': 'VARCHAR'} reads the column as text";
  };
  // Without a filter, the first misfit ends the batch; with one, its row becomes NULL and the rest go on.
  const bool stop_at_misfit = selected.empty();
  uint64_t good = rows;
  auto misfit = [&](uint64_t r, std::string_view raw) {
    if (good == rows) {
      fail(r, raw);
      good = r;
    }
  };
  Buffer values, offsets;
  auto fixed = [&]<typename T>(auto parse) {
    auto buffer = MutableBuffer::Allocate(budget_, std::max<uint64_t>(rows, 1) * sizeof(T));
    auto* out = reinterpret_cast<T*>(buffer.data());
    for (uint64_t r = 0; r < rows; ++r) {
      bool null;
      const auto raw = text_of(r, null);
      out[r] = T{};
      if (null) {
        ++nulls;
        continue;
      }
      const bool spaces = !raw.empty() && (IsSpace(raw.front()) || IsSpace(raw.back()));
      if (!parse(spaces ? TrimSpaces(raw) : raw, out[r])) {
        misfit(r, raw);
        out[r] = T{};
        ++nulls;
        if (stop_at_misfit) break;
        continue;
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
        const auto raw = text_of(r, null);
        if (null) {
          ++nulls;
          continue;
        }
        if (!ParseBoolean(TrimSpaces(raw), flag)) {
          misfit(r, raw);
          ++nulls;
          if (stop_at_misfit) break;
          continue;
        }
        valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
        if (flag) bits[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
      }
      values = std::move(buffer).Freeze();
      break;
    }
    case CsvType::kBigint:
      fixed.operator()<int64_t>([](std::string_view text, int64_t& out) {
        return ParseShortInteger(text, out) || ParseBigint(text, out);
      });
      break;
    case CsvType::kDecimal:
      fixed.operator()<__int128>([](std::string_view text, __int128& out) { return ParseDecimal38(text, out); });
      break;
    case CsvType::kDouble:
      fixed.operator()<double>([](std::string_view text, double& out) {
        if (ParseShortDecimal(text, out)) return true;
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
      // Decoding never makes a field longer, and Latin-1 at most doubles it: that bounds the text of the batch, which
      // goes straight into its buffer.
      uint64_t bound = 0;
      for (uint64_t r = 0; r < rows; ++r) bound += field_at(r).size();
      if (options.latin1) bound *= 2;
      if (bound > static_cast<uint64_t>(std::numeric_limits<int32_t>::max()))
        throw EngineError(ErrorCode::ResourceLimit, plan.Where() + ": a batch has more than 2 GiB of text");
      auto offset_buffer = MutableBuffer::Allocate(budget_, (rows + 1) * sizeof(int32_t));
      auto* offs = reinterpret_cast<int32_t*>(offset_buffer.data());
      // Text that is all ASCII is valid, and one look at the whole batch is cheaper than one at each value.
      const bool ascii = !options.latin1 && AsciiBatch(c);
      auto text_buffer = MutableBuffer::Allocate(budget_, bound + kShortCopy);
      auto* text = reinterpret_cast<char*>(text_buffer.data());
      uint64_t size = 0;
      offs[0] = 0;
      bool stopped = false;
      for (uint64_t r = 0; r < rows; ++r) {
        bool null = true;
        const auto raw = stopped ? std::string_view() : text_of(r, null);
        if (null) {
          ++nulls;
        } else if (options.latin1) {
          for (const char byte : raw) {
            const auto ch = static_cast<unsigned char>(byte);
            if (ch < 0x80) {
              text[size++] = byte;
            } else {
              text[size++] = static_cast<char>(0xC0 | (ch >> 6));
              text[size++] = static_cast<char>(0x80 | (ch & 0x3F));
            }
          }
          valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
        } else if (ascii && raw.size() <= kShortCopy && raw.data() >= bytes.data() &&
                   raw.data() + kShortCopy <= bytes.data() + bytes.size()) {
          std::memcpy(text + size, raw.data(), kShortCopy);  // past its end too, which the next value replaces
          size += raw.size();
          valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
        } else if (!ascii && !IsValidUtf8(raw)) {
          if (good == rows) {
            error = "line " + std::to_string(LineAt(c, field_at(r).begin)) + ": invalid UTF-8 in column " +
                    plan.schema.fields[column].name + "; encoding='latin-1' reads Latin-1 text";
            good = r;
          }
          ++nulls;
          stopped = stop_at_misfit;
        } else {
          std::memcpy(text + size, raw.data(), raw.size());
          size += raw.size();
          valid[r / 8] |= static_cast<uint8_t>(1u << (r % 8));
        }
        offs[r + 1] = static_cast<int32_t>(size);
      }
      values = std::move(text_buffer).Freeze();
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
  // A pipe's writer can take as long as the application's reads: the stage tells the scan when to stop.
  bool ReadsHostFiles() const override { return planned_->in_order; }
  bool WaitsForOthers() const override { return planned_->input->ReadOnce(); }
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
                                      CsvScanSettings settings, Sniffed* sniffed) {
  auto planned = std::make_shared<Planned>();
  planned->input = std::move(input);
  planned->options = options;
  planned->chunk_bytes = settings.chunk_bytes ? settings.chunk_bytes : kOrderedChunkBytes;
  // A sample of a number of rows is cut to fit; one of the whole file cannot be.
  const bool whole_file = options.sample_bytes == CsvOptions::kWholeFile;
  const std::string where = "CSV file '" + planned->input->path() + "'";
  auto plan = [&](std::string_view sample, bool whole) {
    planned->sniffed = Sniff(sample, whole, options, where);
    if (sniffed) *sniffed = planned->sniffed;
    for (size_t c = 0; c < planned->sniffed.names.size(); ++c)
      planned->schema.fields.push_back({planned->sniffed.names[c], TypeOf(planned->sniffed.types[c]), true, {}});
  };
  if (planned->input->InOrder()) {
    // Sampled at its start: one byte more than the sample tells whether it is the whole input.
    planned->in_order = true;
    const uint64_t most = options.most_sample_bytes;
    const uint64_t want = whole_file ? most : std::min(options.sample_bytes, most);
    const auto head = planned->input->Head(want == std::numeric_limits<uint64_t>::max() ? want : want + 1);
    if (whole_file && head.size() > most)
      throw EngineError(ErrorCode::ResourceLimit, where + " has more bytes to sample than the query memory limit of " +
                                                      std::to_string(most) + " bytes; give sample_size a number of rows");
    plan(std::string_view(head).substr(0, std::min<uint64_t>(head.size(), want)), head.size() <= want);
    return std::make_shared<Plan>(std::move(planned));
  }
  planned->size = planned->input->size();
  const uint64_t sample_size =
      std::min({planned->size, options.sample_bytes, whole_file ? planned->size : options.most_sample_bytes});
  if (sample_size > options.most_sample_bytes)
    throw EngineError(ErrorCode::ResourceLimit,
                      "CSV file '" + planned->input->path() + "' has " + std::to_string(sample_size) +
                          " bytes to sample, more than the query memory limit of " +
                          std::to_string(options.most_sample_bytes) + " bytes; give sample_size a number of rows");
  std::string sample(sample_size, '\0');
  planned->input->Read(0, {sample.data(), sample.size()});
  plan({sample.data(), sample.size()}, sample_size == planned->size);
  const uint64_t rows_start = planned->sniffed.rows_start;
  if (!settings.chunk_bytes) planned->chunk_bytes = std::max(kFileChunkBytes, planned->size / kMostChunks + 1);
  planned->chunks =
      rows_start >= planned->size ? 0 : (planned->size - rows_start + planned->chunk_bytes - 1) / planned->chunk_bytes;
  return std::make_shared<Plan>(std::move(planned));
}

}  // namespace quixote::detail::csv
