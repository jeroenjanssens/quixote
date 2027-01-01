// SPDX-License-Identifier: MIT
// The CSV writer of docs/design/csv.md: a QuerySink whose preparation contexts format batches in parallel, and whose
// I/O context writes them in the order of the query as they come.
#include "csv/write.h"

#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>

#include "batch.h"
#include "cast_text.h"
#include "digits.h"
#include "memory.h"
#include "output_file.h"
#include "pipeline.h"
#include "profile.h"
#include "query.h"
#include "quixote/csv.h"
#include "quixote/error.h"
#include "runtime.h"
#include "shared_subplan.h"
#include "sink.h"
#include "temporal.h"
#include "write_file.h"

namespace quixote::detail::csv {
namespace {
// Contexts that format. One writes what they make, and these are enough to keep it busy; each wake of the query wakes all
// of them that wait, so more cost time. StartSink gives no more than the runtime has CPUs.
constexpr size_t kMostPreparations = 8;
// About the most text of the rows that a context formats at once, and that one write gets. With little memory, a
// sixteenth of the query's memory, but not less than the least.
constexpr uint64_t kSliceBytes = 256 << 10, kLeastSliceBytes = 4 << 10;

bool Bit(const Buffer& bits, uint64_t index) {
  return (reinterpret_cast<const uint8_t*>(bits.data())[index >> 3] >> (index & 7)) & 1;
}

template <class T>
T Load(const Column& column, uint64_t row, size_t width = sizeof(T)) {
  T value{};
  std::memcpy(&value, column.values.data() + (column.offset + row) * width, width);
  return value;
}

bool Writable(const Type& type) {
  if (type.is_nested()) return false;
  switch (type.id()) {
    case TypeId::Boolean: case TypeId::Int8: case TypeId::Int16: case TypeId::Int32: case TypeId::Int64:
    case TypeId::UInt8: case TypeId::UInt16: case TypeId::UInt32: case TypeId::UInt64:
    case TypeId::Float32: case TypeId::Float64: case TypeId::Decimal128:
    case TypeId::Date32: case TypeId::kDate64: case TypeId::Timestamp: case TypeId::kTime32: case TypeId::kTime64:
    case TypeId::Utf8: case TypeId::kLargeUtf8: case TypeId::Binary: case TypeId::kLargeBinary:
      return true;
    default:
      return false;
  }
}

// The most bytes of the text of a value of a type of fixed width, without quotes. Text and BLOBs have none.
uint64_t MostWidth(const Type& type) {
  switch (type.id()) {
    case TypeId::Boolean: return 5;
    case TypeId::Int8: return 4;
    case TypeId::Int16: return 6;
    case TypeId::Int32: return 11;
    case TypeId::Int64: case TypeId::UInt64: return 20;
    case TypeId::UInt8: return 3;
    case TypeId::UInt16: return 5;
    case TypeId::UInt32: return 10;
    case TypeId::Float32: case TypeId::Float64: return 32;
    case TypeId::Decimal128: return 48;  // FormatDecimal
    case TypeId::Date32: case TypeId::kDate64: case TypeId::Timestamp: case TypeId::kTime32: case TypeId::kTime64:
      return 64;  // FormatTemporal
    default: return 0;
  }
}

uint64_t OffsetAt(const Column& column, uint64_t row) {
  const auto at = column.offset + row;
  if (column.offset_width == 8) {
    uint64_t value;
    std::memcpy(&value, column.offsets.data() + at * 8, 8);
    return value;
  }
  uint32_t value;
  std::memcpy(&value, column.offsets.data() + at * 4, 4);
  return value;
}

// Appends the text of the rows of a batch to a buffer of the query.
class Formatter {
 public:
  Formatter(const Schema& schema, const CsvWriteOptions& options)
      : schema_(schema), delim_(options.delim),
        // A number, a date or a boolean can hold a digit, a letter (nan, inf, 1e+300, true, BC) or one of these. With
        // such a delimiter, those values are quoted where they hold it, as text is.
        check_all_(std::isalnum(static_cast<unsigned char>(options.delim)) ||
                   std::string_view(" +-.:()").find(options.delim) != std::string_view::npos) {
    // A delimiter or a line end after each value, and quotes around each.
    row_bytes_ = 3 * schema.fields.size();
    for (const auto& field : schema.fields) row_bytes_ += MostWidth(field.type);
  }

  std::string Header() const {
    std::string text;
    for (size_t i = 0; i < schema_.fields.size(); ++i) {
      if (i) text += delim_;
      const auto& name = schema_.fields[i].name;
      std::string field(2 * name.size() + 2 + kSlack, '\0');
      text.append(field.data(), Text(name, field.data()));
    }
    return text + '\n';
  }

  // The most bytes that rows [begin, begin + count) of the batch can take: text can have each quote doubled, and the
  // text of a BLOB is at most four bytes for each of its own.
  uint64_t MostBytes(const Batch& batch, uint64_t begin, uint64_t count) const {
    const auto columns = Columns(batch);
    uint64_t bytes = count * row_bytes_;
    for (size_t i = 0; i < columns.size(); ++i) {
      const auto& type = schema_.fields[i].type;
      if (!type.has_byte_offsets()) continue;
      const uint64_t payload = OffsetAt(columns[i], begin + count) - OffsetAt(columns[i], begin);
      bytes += payload * (type.is_text() ? 2 : 4);
    }
    return bytes;
  }

  // How many rows from `begin` on take at most `target` bytes, by MostBytes: at least one, and at most the rest of the
  // batch. A binary search over the offsets, not a look at each row.
  uint64_t SliceRows(const Batch& batch, uint64_t begin, uint64_t target) const {
    uint64_t low = 1, high = batch.num_rows() - begin;
    if (MostBytes(batch, begin, high) <= target) return high;
    while (low < high) {
      const uint64_t middle = low + (high - low + 1) / 2;
      if (MostBytes(batch, begin, middle) <= target) low = middle;
      else high = middle - 1;
    }
    return low;
  }

  // Writes the rows at `out`, which has room for MostBytes and kSlack more. Returns the end of their text.
  char* Rows(const Batch& batch, uint64_t begin, uint64_t count, char* out, std::pmr::memory_resource* memory) const {
    const auto columns = Columns(batch);
    for (uint64_t row = begin; row < begin + count; ++row) {
      for (size_t i = 0; i < columns.size(); ++i) {
        if (i) *out++ = delim_;
        out = Value(schema_.fields[i].type, columns[i], row, out, memory);
      }
      *out++ = '\n';
    }
    return out;
  }

  // What a value may write past the end of its text, before the next one goes there.
  static constexpr uint64_t kSlack = 64;

 private:
  static constexpr uint64_t kOnes = 0x0101'0101'0101'0101;
  static uint64_t HasByte(uint64_t word, char c) {
    const uint64_t x = word ^ (kOnes * static_cast<unsigned char>(c));
    return (x - kOnes) & ~x & (kOnes * 0x80);
  }

  // Quoted when it holds the delimiter, a quote or a line break, starts or ends with a space, or is empty: an empty
  // field is NULL.
  char* Text(std::string_view text, char* out) const {
    const size_t size = text.size();
    bool quote = text.empty() || text.front() == ' ' || text.back() == ' ';
    if (!quote && size >= 8) {
      // Copies words of eight bytes, the last of which can overlap the one before, and looks at each.
      uint64_t found = 0;
      const auto copy = [&](size_t at) {
        uint64_t word;
        std::memcpy(&word, text.data() + at, 8);
        std::memcpy(out + at, &word, 8);
        found |= HasByte(word, delim_) | HasByte(word, '"') | HasByte(word, '\n') | HasByte(word, '\r');
      };
      for (size_t at = 0; at + 8 < size; at += 8) copy(at);
      copy(size - 8);
      quote = found != 0;
    } else if (!quote) {
      for (size_t at = 0; at < size; ++at) {
        const char c = out[at] = text[at];
        quote |= c == delim_ || c == '"' || c == '\n' || c == '\r';
      }
    }
    if (!quote) return out + size;
    *out++ = '"';
    for (const char c : text) {
      if (c == '"') *out++ = '"';
      *out++ = c;
    }
    *out++ = '"';
    return out;
  }

  // Ends a value at [begin, end) that is not text, which can hold the delimiter only if check_all_.
  char* Plain(char* begin, char* end) const {
    if (!check_all_ || std::find(begin, end, delim_) == end) return end;
    std::memmove(begin + 1, begin, static_cast<size_t>(end - begin));
    *begin = '"';
    end[1] = '"';
    return end + 2;
  }

  // A double as FormatFloat writes it. One with few digits, such as a price, is a whole number divided by a power of ten:
  // with at most 15 digits, the fewest that give the same double are its shortest text.
  static char* Double(double value, char* out) {
    static constexpr double kPowers[] = {1e1, 1e2, 1e3, 1e4, 1e5, 1e6};
    static constexpr uint64_t kWhole[] = {10, 100, 1'000, 10'000, 100'000, 1'000'000};
    const double size = std::fabs(value);
    if (size >= 1e-3 && size < 1e9) {
      for (int places = 1; places <= 6; places += places == 2 ? 2 : 1) {
        const auto number = static_cast<uint64_t>(size * kPowers[places - 1] + 0.5);
        if (static_cast<double>(number) / kPowers[places - 1] != size) continue;
        if (std::signbit(value)) *out++ = '-';
        out = PutNumber(out, number / kWhole[places - 1]);
        *out++ = '.';
        PutFewDigits(out, number % kWhole[places - 1], places);
        // Zeros at the end are not of the shortest text, but one digit stays.
        while (places > 1 && out[places - 1] == '0') --places;
        return out + places;
      }
    }
    return out + FormatFloat(value, out);
  }

  char* Value(const Type& type, const Column& column, uint64_t row, char* out, std::pmr::memory_resource* memory) const {
    if (column.validity.size() && !Bit(column.validity, column.offset + row)) return out;
    const auto integer = [&](auto value) {
      char* at = out;
      auto size = static_cast<uint64_t>(value);
      if (value < 0) {
        *at++ = '-';
        size = 0 - size;
      }
      return Plain(out, PutNumber(at, size));
    };
    switch (type.id()) {
      case TypeId::Boolean: {
        const bool flag = Bit(column.values, column.offset + row);
        std::memcpy(out, flag ? "true\0" : "false", 5);
        return Plain(out, out + (flag ? 4 : 5));
      }
      case TypeId::Int8: return integer(Load<int8_t>(column, row));
      case TypeId::Int16: return integer(Load<int16_t>(column, row));
      case TypeId::Int32: return integer(Load<int32_t>(column, row));
      case TypeId::Int64: return integer(Load<int64_t>(column, row));
      case TypeId::UInt8: return integer(Load<uint8_t>(column, row));
      case TypeId::UInt16: return integer(Load<uint16_t>(column, row));
      case TypeId::UInt32: return integer(Load<uint32_t>(column, row));
      case TypeId::UInt64: return integer(Load<uint64_t>(column, row));
      case TypeId::Float32: return Plain(out, out + FormatFloat(Load<float>(column, row), out));
      case TypeId::Float64: return Plain(out, Double(Load<double>(column, row), out));
      case TypeId::Decimal128: {
        // A scan can keep small decimals in 4 or 8 bytes.
        __int128 value;
        if (column.value_width == 4) value = Load<int32_t>(column, row);
        else if (column.value_width == 8) value = Load<int64_t>(column, row);
        else value = Load<__int128>(column, row);
        return Plain(out, out + FormatDecimal(value, type.scale(), out));
      }
      case TypeId::Date32: case TypeId::kTime32:
        return Plain(out, out + FormatTemporal(Load<int32_t>(column, row), type, out));
      case TypeId::kDate64: case TypeId::Timestamp: case TypeId::kTime64:
        return Plain(out, out + FormatTemporal(Load<int64_t>(column, row), type, out));
      case TypeId::Utf8: case TypeId::kLargeUtf8: case TypeId::Binary: case TypeId::kLargeBinary: {
        const auto begin = OffsetAt(column, row), end = OffsetAt(column, row + 1);
        const std::string_view bytes(reinterpret_cast<const char*>(column.values.data()) + begin, end - begin);
        if (type.is_text()) return Text(bytes, out);
        // In memory of the query, as the rest of the text.
        std::pmr::string blob(FormattedBlobSize(bytes), '\0', memory);
        FormatBlob(bytes, blob.data());
        return Text(blob, out);
      }
      default:
        throw EngineError(ErrorCode::Internal, "CSV cannot write " + type.ToString());
    }
  }

  const Schema& schema_;
  const char delim_;
  const bool check_all_;
  uint64_t row_bytes_ = 0;  // of the values of fixed width, and of the quotes and delimiters of all
};

class Writer final : public QuerySink {
 public:
  Writer(std::shared_ptr<QueryBudget> budget, std::shared_ptr<BudgetResource> resource, uint64_t limit, Schema schema,
         std::shared_ptr<WriteFile> file, const CsvWriteOptions& options, size_t preparations)
      : budget_(std::move(budget)), resource_(std::move(resource)), schema_(std::move(schema)), formatter_(schema_, options),
        file_(std::move(file)), window_(2 * std::max<size_t>(preparations, 1)), most_bytes_(limit / 4),
        slice_bytes_(std::clamp<uint64_t>(most_bytes_ / 4, kLeastSliceBytes, kSliceBytes)) {
    if (options.header) {
      const std::string header = formatter_.Header();
      auto text = MutableBuffer::Allocate(budget_, header.size());
      std::memcpy(text.data(), header.data(), header.size());
      slots_.emplace_back(Formatted{std::move(text), header.size(), 0});
      ++taken_;
    }
  }

  // Takes the next rows, in the order of the query, and formats them outside of the lock. A slice of a batch has about
  // kSliceBytes of text, so that a large batch does not need its whole text at once; the rest of it waits for the next
  // context.
  InvokeResult Prepare(QueryState& query, OutputState& output, size_t) override {
    if (cancelled_) return InvokeResult::Cancelled;
    std::optional<Batch> batch;
    uint64_t number = 0, begin = 0, rows = 0, bound = 0;
    bool took = false;  // a batch of the producers, whose place they can fill again
    bool at_end = false, wake = false;
    {
      std::scoped_lock lock(mutex_, output.mutex);
      if (eof_) return InvokeResult::Finished;
      const uint64_t outstanding = taken_ - written_;
      if (outstanding >= window_) {
        blocked_ = true;
        return InvokeResult::Waiting;
      }
      if (!carry_) {
        if (output.batch) {
          carry_ = std::move(output.batch);
          output.batch.reset();
          carry_offset_ = 0;
          took = true;
          if (auto* op = ProfileScope::Current()) op->Input(carry_->num_rows());
        } else if (output.finished) {
          eof_ = at_end = true;
        } else {
          return InvokeResult::Waiting;
        }
      }
      if (carry_) {
        // The rows whose text fits a slice, by the offsets of their text: a binary search, not a look at each row.
        const uint64_t count = carry_->num_rows() - carry_offset_ ? formatter_.SliceRows(*carry_, carry_offset_, slice_bytes_) : 0;
        const uint64_t most = formatter_.MostBytes(*carry_, carry_offset_, count);
        // What is formatted and not yet written, and what is being formatted, stay within a quarter of the query's
        // memory. One slice is always taken when nothing waits to be written.
        if (outstanding && held_ + formatting_bytes_ + most > most_bytes_) {
          blocked_ = true;
          if (!took) return InvokeResult::Waiting;
        } else {
          batch = *carry_;
          begin = carry_offset_;
          rows = count;
          bound = most;
          carry_offset_ += rows;
          if (carry_offset_ == batch->num_rows()) carry_.reset();
          number = taken_++;
          formatting_bytes_ += bound;
          slots_.emplace_back();
        }
      }
      // A wake is for every context of the query that waits, so it is only for news: room for the producers' next batch,
      // rows for another formatter, or the end.
      wake = took || carry_ || at_end;
    }
    if (wake) query.Wake();
    if (!batch) return at_end ? InvokeResult::Finished : InvokeResult::Waiting;
    // Its text never grows past the bound, so it is never copied.
    auto text = MutableBuffer::Allocate(budget_, bound + Formatter::kSlack);
    char* const first = reinterpret_cast<char*>(text.data());
    const auto size = static_cast<uint64_t>(formatter_.Rows(*batch, begin, rows, first, resource_.get()) - first);
    batch.reset();
    {
      std::lock_guard lock(mutex_);
      formatting_bytes_ -= bound;
      held_ += text.size();
      slots_[number - popped_].emplace(Formatted{std::move(text), size, rows});
      // The writer waits for the first slot. One that writes looks at the next when it is done.
      wake = number == popped_ && !in_flight_;
    }
    if (wake) query.Wake();
    return InvokeResult::Ready;
  }

  // Writes the formatted batches in order, one at a time, and finishes the file when all are written.
  InvokeResult Write(QueryState& query, size_t index) override {
    std::unique_lock lock(mutex_);
    if (published_) return InvokeResult::Finished;
    if (in_flight_) return InvokeResult::Waiting;
    if (!slots_.empty() && slots_.front()) {
      // Shared, because the body of the I/O has to be copyable. It is never copied.
      auto chunk = std::make_shared<Formatted>(std::move(*slots_.front()));
      slots_.pop_front();
      ++popped_;
      in_flight_ = true;
      lock.unlock();
      query.StartIO(index, [this, &query, chunk = std::move(chunk)]() mutable {
        if (cancelled_) throw EngineError(ErrorCode::Cancelled, "CSV write cancelled");
        if (chunk->size) file_->Write(std::span<const std::byte>(chunk->text.data(), chunk->size));
        if (auto* op = ProfileScope::Current()) op->Output(chunk->rows);
        const auto bytes = chunk->text.size();
        chunk.reset();
        bool wake = false;
        {
          std::lock_guard done(mutex_);
          in_flight_ = false;
          ++written_;
          held_ -= std::min<uint64_t>(held_, bytes);
          // This context goes on by itself. Formatters that waited for room get it once half of it is free, not one
          // slice at a time.
          if (blocked_ && (taken_ == written_ || (taken_ - written_ <= window_ / 2 && held_ + formatting_bytes_ <= most_bytes_ / 2))) {
            blocked_ = false;
            wake = true;
          }
        }
        if (wake) query.Wake();
      });
      return InvokeResult::Waiting;
    }
    if (!eof_ || !slots_.empty()) return InvokeResult::Waiting;
    in_flight_ = true;
    lock.unlock();
    // The file appears only when no other work of the query can fail any more.
    query.StartPublish(index, [this, &query] {
      if (cancelled_ || query.IsTerminal()) throw EngineError(ErrorCode::Cancelled, "CSV write cancelled");
      file_->Finish();
      query.MarkPublished();
      {
        std::lock_guard done(mutex_);
        published_ = true;
        in_flight_ = false;
      }
      query.Wake();
    });
    return InvokeResult::Waiting;
  }

  void RequestCancel() noexcept override {
    cancelled_ = true;
    file_->RequestCancel();
  }

 private:
  struct Formatted {
    MutableBuffer text;
    uint64_t size = 0;  // of the text in it
    uint64_t rows = 0;
  };

  std::shared_ptr<QueryBudget> budget_;
  std::shared_ptr<BudgetResource> resource_;
  Schema schema_;
  Formatter formatter_;
  std::shared_ptr<WriteFile> file_;
  const uint64_t window_, most_bytes_, slice_bytes_;
  std::mutex mutex_;
  // From the next one to write on, the batches that were taken: each is formatted or still being formatted. The
  // first has the number popped_; one that has left them may still be being written.
  std::pmr::deque<std::optional<Formatted>> slots_{resource_.get()};
  uint64_t taken_ = 0, popped_ = 0, written_ = 0;
  // The bytes of the slices that are formatted and not yet written, and the most bytes of those being formatted.
  uint64_t held_ = 0, formatting_bytes_ = 0;
  // The rest of the batch that is being sliced, from carry_offset_ on.
  std::optional<Batch> carry_;
  uint64_t carry_offset_ = 0;
  bool eof_ = false, in_flight_ = false, published_ = false;
  bool blocked_ = false;  // a formatter found no room
  std::atomic<bool> cancelled_{false};
};

void CheckOptions(const Schema& schema, const CsvWriteOptions& options) {
  if (options.delim == '"' || options.delim == '\n' || options.delim == '\r' || options.delim == '\0')
    throw EngineError(ErrorCode::Invalid, "CSV cannot write with the delimiter " + DescribeChar(options.delim));
  for (const auto& field : schema.fields)
    if (!Writable(field.type))
      throw EngineError(ErrorCode::NotImplemented,
                        "CSV cannot write column '" + field.name + "' of type " + field.type.ToString());
}
}  // namespace

std::string DescribeChar(char c) {
  if (c == '\t') return "'\\t'";
  if (c == '\n') return "'\\n'";
  if (c == '\r') return "'\\r'";
  if (c == '\0') return "'\\0'";
  return std::string("'") + c + "'";
}

SinkExecution StartWrite(const Query& query, std::shared_ptr<WriteFile> file, const CsvWriteOptions& options,
                         ExecutionOptions execution) {
  const auto& schema = QueryAccess::OutputSchema(query);
  CheckOptions(schema, options);
  // To wake other threads for a few rows takes longer than to write them.
  const bool few = QueryAccess::HasFewRows(query);
  const bool calls_application = file->CallsApplication();
  return QueryAccess::StartSink(query, [file = std::move(file), options](const Schema& schema, std::shared_ptr<QueryBudget> budget, size_t preparations) {
    auto resource = std::make_shared<BudgetResource>(budget);
    const uint64_t limit = budget->state()->limit;
    return std::allocate_shared<Writer>(ResourceAllocator<Writer>(resource), budget, resource, limit, schema, file, options, preparations);
  }, few ? 1 : kMostPreparations, execution, {.profile_name = "CsvWrite", .calls_application = calls_application, .serial_start = few});
}

void WriteToFile(const Query& query, std::shared_ptr<OutputFile> file, const CsvWriteOptions& options,
                 ExecutionOptions execution, bool calls_application) {
  if (!file) throw EngineError(ErrorCode::Invalid, "WriteCsv needs a file");
  execution.profile = false;  // Nobody would get it, and it could fail after the file is finished.
  std::shared_ptr<HostWriteFile> target;
  std::exception_ptr error;
  try {
    if (options.overwrite) throw EngineError(ErrorCode::Invalid, "overwrite is only for a CSV file with a path");
    // This thread waits for the write, which a thread of the runtime must not. Known before the write starts, or
    // Abandon() could run beside a call of the file.
    RuntimeAccess::CheckExternal(QueryAccess::Data(query).binding);
    target = std::make_shared<HostWriteFile>(*file, kCsvFile, calls_application);
    StartWrite(query, target, options, execution).Finish();
  } catch (...) {
    error = std::current_exception();
  }
  if (!target || !target->finish_called()) {
    file->Abandon();
    std::rethrow_exception(error);
  }
  // From here on only Finish() counts, as for WriteParquet.
  if (target->finish_error()) std::rethrow_exception(target->finish_error());
}
}  // namespace quixote::detail::csv

namespace quixote {
void WriteCsv(const Query& query, const std::string& path, CsvWriteOptions options, ExecutionOptions execution) {
  detail::csv::StartWrite(query, detail::OpenWriteFile(path, options.overwrite, {}, detail::kCsvFile), options, execution)
      .Finish();
}

void WriteCsv(const Query& query, std::shared_ptr<OutputFile> file, CsvWriteOptions options, ExecutionOptions execution) {
  detail::csv::WriteToFile(query, std::move(file), options, std::move(execution), true);
}
}  // namespace quixote
