// SPDX-License-Identifier: MIT
// The CSV writer of docs/design/csv.md: a QuerySink whose preparation contexts format batches in parallel, and whose
// I/O context writes them in the order of the query as they come.
#include "csv/write.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>

#include "batch.h"
#include "cast_text.h"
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
// StartSink gives no more preparation contexts than the runtime has CPUs.
constexpr size_t kMostPreparations = 1024;
// About the most text of the rows that a context formats at once, and that one write gets. With little memory, a
// sixteenth of the query's memory, but not less than the least.
constexpr uint64_t kSliceBytes = 256 << 10, kLeastSliceBytes = 4 << 10;
constexpr uint64_t kFirstRows = 1024;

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

// Appends the text of the rows of a batch to a buffer of the query.
class Formatter {
 public:
  Formatter(const Schema& schema, const CsvWriteOptions& options) : schema_(schema), delim_(options.delim) {}

  void Header(std::pmr::string& out) const {
    for (size_t i = 0; i < schema_.fields.size(); ++i) {
      if (i) out += delim_;
      Text(schema_.fields[i].name, out);
    }
    out += '\n';
  }

  void Rows(const Batch& batch, uint64_t begin, uint64_t count, std::pmr::string& out) const {
    const auto columns = Columns(batch);
    for (uint64_t row = begin; row < begin + count; ++row) {
      for (size_t i = 0; i < columns.size(); ++i) {
        if (i) out += delim_;
        Value(schema_.fields[i].type, columns[i], row, out);
      }
      out += '\n';
    }
  }

 private:
  // Quoted when it holds the delimiter, a quote or a line break, starts or ends with a space, or is empty: an empty
  // field is NULL.
  void Text(std::string_view text, std::pmr::string& out) const {
    bool quote = text.empty() || text.front() == ' ' || text.back() == ' ';
    if (!quote)
      for (const char c : text)
        if (c == delim_ || c == '"' || c == '\n' || c == '\r') {
          quote = true;
          break;
        }
    if (!quote) {
      out.append(text);
      return;
    }
    out += '"';
    for (const char c : text) {
      if (c == '"') out += '"';
      out += c;
    }
    out += '"';
  }

  void Value(const Type& type, const Column& column, uint64_t row, std::pmr::string& out) const {
    if (column.validity.size() && !Bit(column.validity, column.offset + row)) return;
    char buffer[64];
    const auto put = [&](size_t size) { out.append(buffer, size); };
    const auto integer = [&](auto value) { put(static_cast<size_t>(std::to_chars(buffer, buffer + sizeof(buffer), value).ptr - buffer)); };
    switch (type.id()) {
      case TypeId::Boolean: out += Bit(column.values, column.offset + row) ? "true" : "false"; return;
      case TypeId::Int8: return integer(Load<int8_t>(column, row));
      case TypeId::Int16: return integer(Load<int16_t>(column, row));
      case TypeId::Int32: return integer(Load<int32_t>(column, row));
      case TypeId::Int64: return integer(Load<int64_t>(column, row));
      case TypeId::UInt8: return integer(Load<uint8_t>(column, row));
      case TypeId::UInt16: return integer(Load<uint16_t>(column, row));
      case TypeId::UInt32: return integer(Load<uint32_t>(column, row));
      case TypeId::UInt64: return integer(Load<uint64_t>(column, row));
      case TypeId::Float32: return put(FormatFloat(Load<float>(column, row), buffer));
      case TypeId::Float64: return put(FormatFloat(Load<double>(column, row), buffer));
      case TypeId::Decimal128: {
        // A scan can keep small decimals in 4 or 8 bytes.
        __int128 value;
        if (column.value_width == 4) value = Load<int32_t>(column, row);
        else if (column.value_width == 8) value = Load<int64_t>(column, row);
        else value = Load<__int128>(column, row);
        return put(FormatDecimal(value, type.scale(), buffer));
      }
      case TypeId::Date32: case TypeId::kTime32:
        return put(FormatTemporal(Load<int32_t>(column, row), type, buffer));
      case TypeId::kDate64: case TypeId::Timestamp: case TypeId::kTime64:
        return put(FormatTemporal(Load<int64_t>(column, row), type, buffer));
      case TypeId::Utf8: case TypeId::kLargeUtf8: case TypeId::Binary: case TypeId::kLargeBinary: {
        const auto at = column.offset + row;
        uint64_t begin, end;
        if (column.offset_width == 8) {
          std::memcpy(&begin, column.offsets.data() + at * 8, 8);
          std::memcpy(&end, column.offsets.data() + (at + 1) * 8, 8);
        } else {
          uint32_t b, e;
          std::memcpy(&b, column.offsets.data() + at * 4, 4);
          std::memcpy(&e, column.offsets.data() + (at + 1) * 4, 4);
          begin = b, end = e;
        }
        const std::string_view bytes(reinterpret_cast<const char*>(column.values.data()) + begin, end - begin);
        if (type.is_text()) return Text(bytes, out);
        std::string blob(FormattedBlobSize(bytes), '\0');
        FormatBlob(bytes, blob.data());
        return Text(blob, out);
      }
      default:
        throw EngineError(ErrorCode::Internal, "CSV cannot write " + type.ToString());
    }
  }

  const Schema& schema_;
  const char delim_;
};

class Writer final : public QuerySink {
 public:
  Writer(std::shared_ptr<BudgetResource> resource, uint64_t limit, Schema schema, std::shared_ptr<WriteFile> file,
         const CsvWriteOptions& options, size_t preparations)
      : resource_(std::move(resource)), schema_(std::move(schema)), formatter_(schema_, options),
        file_(std::move(file)), window_(2 * std::max<size_t>(preparations, 1)), most_bytes_(limit / 4),
        slice_bytes_(std::clamp<uint64_t>(most_bytes_ / 4, kLeastSliceBytes, kSliceBytes)) {
    if (options.header) {
      std::pmr::string header(resource_.get());
      formatter_.Header(header);
      slots_.emplace_back(Formatted(std::move(header), 0));
      ++taken_;
    }
  }

  // Takes the next rows, in the order of the query, and formats them outside of the lock. A slice of a batch has about
  // kSliceBytes of text, so that a large batch does not need its whole text at once; the rest of it waits for the next
  // context.
  InvokeResult Prepare(QueryState& query, OutputState& output, size_t) override {
    if (cancelled_) return InvokeResult::Cancelled;
    std::optional<Batch> batch;
    uint64_t number = 0, begin = 0, rows = 0, reserve = 0;
    {
      std::scoped_lock lock(mutex_, output.mutex);
      if (eof_) return InvokeResult::Finished;
      if (!HasRoom()) return InvokeResult::Waiting;
      if (!carry_) {
        if (output.batch) {
          carry_ = std::move(output.batch);
          output.batch.reset();
          carry_offset_ = 0;
          if (auto* op = ProfileScope::Current()) op->Input(carry_->num_rows());
        } else if (output.finished) {
          eof_ = true;
        } else {
          return InvokeResult::Waiting;
        }
      }
      if (carry_) {
        batch = *carry_;
        begin = carry_offset_;
        // Until a row has been formatted, nobody knows how long one is.
        const uint64_t most = row_bytes_ ? std::max<uint64_t>(1, slice_bytes_ / row_bytes_) : kFirstRows;
        rows = std::min(batch->num_rows() - begin, most);
        reserve = row_bytes_ ? rows * row_bytes_ + row_bytes_ : 0;
        carry_offset_ += rows;
        if (carry_offset_ == batch->num_rows()) carry_.reset();
        number = taken_++;
        ++formatting_;
        slots_.emplace_back();
      }
    }
    query.Wake();
    if (!batch) return InvokeResult::Finished;
    std::pmr::string text(resource_.get());
    if (reserve) text.reserve(reserve);
    formatter_.Rows(*batch, begin, rows, text);
    batch.reset();
    {
      std::lock_guard lock(mutex_);
      --formatting_;
      held_ += text.capacity();
      if (rows) row_bytes_ = std::max<uint64_t>(row_bytes_, (text.size() + rows - 1) / rows);
      slots_[number - popped_].emplace(std::move(text), rows);
    }
    query.Wake();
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
        if (!chunk->text.empty()) file_->Write(std::as_bytes(std::span(chunk->text.data(), chunk->text.size())));
        if (auto* op = ProfileScope::Current()) op->Output(chunk->rows);
        const auto bytes = chunk->text.capacity();
        chunk.reset();
        {
          std::lock_guard done(mutex_);
          in_flight_ = false;
          ++written_;
          held_ -= std::min<uint64_t>(held_, bytes);
        }
        query.Wake();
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
  // Whether a context may take another slice. One is always taken if nothing waits to be written. Otherwise what is
  // formatted and not yet written, and the slices that are being formatted, stay within a quarter of the query's
  // memory. Until a row is formatted, nobody knows how long one is, so only one slice is formatted at a time.
  bool HasRoom() const {
    const uint64_t outstanding = taken_ - written_;
    if (!outstanding) return true;
    if (outstanding >= window_) return false;
    if (!row_bytes_) return !formatting_;
    return held_ + (formatting_ + 1) * (slice_bytes_ + row_bytes_) <= most_bytes_;
  }

  struct Formatted {
    Formatted(std::pmr::string value, uint64_t count) : text(std::move(value)), rows(count) {}
    std::pmr::string text;
    uint64_t rows = 0;
  };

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
  // The bytes of the slices that are formatted and not yet written, and how many are being formatted.
  uint64_t held_ = 0, formatting_ = 0;
  // The rest of the batch that is being sliced, from carry_offset_ on, and the most bytes that a row has had.
  std::optional<Batch> carry_;
  uint64_t carry_offset_ = 0, row_bytes_ = 0;
  bool eof_ = false, in_flight_ = false, published_ = false;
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
  return QueryAccess::StartSink(query, [file = std::move(file), options](const Schema& schema, std::shared_ptr<QueryBudget> budget, size_t preparations) {
    auto resource = std::make_shared<BudgetResource>(budget);
    const auto limit = budget->state()->limit;
    return std::allocate_shared<Writer>(ResourceAllocator<Writer>(resource), resource, limit, schema, file, options, preparations);
  }, kMostPreparations, execution, {.profile_name = "CsvWrite"});
}
}  // namespace quixote::detail::csv

namespace quixote {
void WriteCsv(const Query& query, const std::string& path, CsvWriteOptions options, ExecutionOptions execution) {
  detail::csv::StartWrite(query, detail::OpenWriteFile(path, options.overwrite, {}, detail::kCsvFile), options, execution)
      .Finish();
}

void WriteCsv(const Query& query, std::shared_ptr<OutputFile> file, CsvWriteOptions options, ExecutionOptions execution) {
  if (!file) throw EngineError(ErrorCode::Invalid, "WriteCsv needs a file");
  execution.profile = false;  // Nobody would get it, and it could fail after the file is finished.
  std::shared_ptr<detail::HostWriteFile> target;
  std::exception_ptr error;
  try {
    if (options.overwrite) throw EngineError(ErrorCode::Invalid, "overwrite is only for a CSV file with a path");
    // This thread waits for the write, which a thread of the runtime must not. Known before the write starts, or
    // Abandon() could run beside a call of the file.
    detail::RuntimeAccess::CheckExternal(detail::QueryAccess::Data(query).binding);
    target = std::make_shared<detail::HostWriteFile>(*file, detail::kCsvFile);
    detail::csv::StartWrite(query, target, options, execution).Finish();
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
}  // namespace quixote
