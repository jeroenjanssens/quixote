// SPDX-License-Identifier: MIT
#pragma once

// The parallel CSV scan of docs/design/csv.md.

#include "batch.h"
#include "csv/file.h"
#include "csv/sniff.h"
#include <memory>

namespace quixote::detail {
class ScanPlan;
}

namespace quixote::detail::csv {

struct CsvScanSettings {
  // The nominal size of a chunk. Tests make it small to put boundaries everywhere.
  uint64_t chunk_bytes = uint64_t{8} << 20;
};

// Sniffs the input and plans a scan of it. Throws EngineError for an input that cannot be read as CSV.
std::shared_ptr<ScanPlan> MakeCsvScan(std::shared_ptr<CsvInput> input, const CsvOptions& options,
                                      CsvScanSettings settings = {});

Type TypeOf(CsvType type);

}  // namespace quixote::detail::csv
