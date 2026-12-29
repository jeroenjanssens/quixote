// SPDX-License-Identifier: MIT
#pragma once
#include <memory>
#include <string>

#include "quixote/csv.h"
#include "sink.h"
#include "write_file.h"

namespace quixote::detail::csv {
// A character as an error message shows it: ',' or '\t'.
std::string DescribeChar(char c);
// Checks the options and the columns, and starts writing the rows of `query` to `file`.
SinkExecution StartWrite(const Query& query, std::shared_ptr<WriteFile> file, const CsvWriteOptions& options,
                         ExecutionOptions execution);
}  // namespace quixote::detail::csv
