// SPDX-License-Identifier: MIT
#include "output_file.h"
#include "query.h"
#include "quixote/error.h"
#include "quixote/parquet.h"
#include "shared_subplan.h"
#include "write.h"

namespace quixote {
ParquetFileInfo WriteParquet(const Query& query, std::shared_ptr<OutputFile> file, ParquetWriteOptions options,
                             ExecutionOptions execution) {
  using namespace detail::parquet_write;
  using detail::HostWriteFile;
  if (!file) throw EngineError(ErrorCode::Invalid, "WriteParquet needs a file");
  execution.profile = false;  // Nobody would get it, and it could fail after the file is finished.
  std::shared_ptr<HostWriteFile> target;
  std::shared_ptr<ParquetFileInfo> info;
  std::exception_ptr error;
  try {
    if (options.overwrite) throw EngineError(ErrorCode::Invalid, "overwrite is only for a Parquet file with a path");
    // This thread waits for the write, which a thread of the runtime must not. Known before the write starts, or
    // Abandon() could run beside a call of the file.
    detail::RuntimeAccess::CheckExternal(detail::QueryAccess::Data(query).binding);
    target = std::make_shared<HostWriteFile>(*file);
    info = std::make_shared<ParquetFileInfo>();
    StartWrite(query, target, std::move(options), execution, info).Finish();
  } catch (...) {
    error = std::current_exception();
  }
  if (!target || !target->finish_called()) {
    file->Abandon();
    std::rethrow_exception(error);
  }
  // From here on only Finish() counts. A cancel that came first must not hide that nobody knows whether there is a
  // file, and nothing that came later can take a finished one back.
  if (target->finish_error()) std::rethrow_exception(target->finish_error());
  return std::move(*info);
}
}  // namespace quixote
