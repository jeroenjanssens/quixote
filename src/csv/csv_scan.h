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
  // 0: what suits the input.
  uint64_t chunk_bytes = 0;
};

// Sniffs the input and plans a scan of it, and gives what the sniffer found to `sniffed` if that is not null. Throws
// EngineError for an input that cannot be read as CSV.
std::shared_ptr<ScanPlan> MakeCsvScan(std::shared_ptr<CsvInput> input, const CsvOptions& options,
                                      CsvScanSettings settings = {}, Sniffed* sniffed = nullptr);

Type TypeOf(CsvType type);

}  // namespace quixote::detail::csv
