// SPDX-License-Identifier: MIT
#pragma once

// read_csv's options by name, as SQL and Python give them.

#include "quixote/csv.h"
#include "sql/catalog.h"
#include <string_view>
#include <vector>

namespace quixote::detail::csv {

// Throws EngineError(Invalid), with `caller` in the message, for a name that is not an option and a value that does
// not fit one.
CsvReadOptions NamedCsvOptions(const std::vector<FileOption>& given, std::string_view caller);

}  // namespace quixote::detail::csv
