// SPDX-License-Identifier: MIT
#pragma once

// The values of CSV fields and the types of columns, as docs/design/csv.md's table says. A value fits a type only if
// that type holds it exactly; otherwise the column is wider or text. The parsers take a field with the spaces around
// it already removed.

#include <cstdint>
#include <string_view>

namespace quixote::detail::csv {

enum class CsvType : uint8_t {
  kBoolean,
  kBigint,
  kDecimal,  // DECIMAL(38, 0)
  kDouble,
  kDate,
  kTime,
  kTimestamp,    // microseconds
  kTimestampNs,  // nanoseconds
  kTimestampTz,  // microseconds, UTC
  kVarchar,
};

const char* TypeName(CsvType type);

bool ParseBoolean(std::string_view text, bool& out);
// Digits with an optional sign, without a leading zero.
bool ParseBigint(std::string_view text, int64_t& out);
bool ParseDecimal38(std::string_view text, __int128& out);

struct NumberShape {
  // Written as an integer: no fraction, no exponent.
  bool integer = false;
  // Such an integer that a double does not hold exactly.
  bool inexact_integer = false;
};
// A decimal number, `inf`, `-inf` or `nan`, that a finite (or the named) double holds, and a nonzero one when the text
// is not zero.
bool ParseDouble(std::string_view text, double& out, NumberShape* shape = nullptr);

// Days since 1970-01-01.
bool ParseDate(std::string_view text, int32_t& out);

struct Clock {
  int64_t nanos = 0;  // since midnight
  int digits = 0;     // of the fraction
};
bool ParseTime(std::string_view text, Clock& out);

struct Stamp {
  int64_t seconds = 0;  // since 1970-01-01 00:00, in UTC when zoned
  int64_t nanos = 0;    // of the second
  int digits = 0;       // of the fraction
  bool date_only = false;
  bool zoned = false;
};
bool ParseStamp(std::string_view text, Stamp& out);
// In the units of each type, false when it does not hold the value.
bool StampMicros(const Stamp& stamp, int64_t& out);
bool StampNanos(const Stamp& stamp, int64_t& out);

// The default NULL tokens of typed columns: NA, N/A, NULL, null, None.
bool IsNullToken(std::string_view text);
// Without spaces and tabs at either end.
std::string_view TrimSpaces(std::string_view text);

// Whether a trimmed value that is not NULL fits a type.
bool Fits(std::string_view value, CsvType type);

// Finds the first type of the table that every value given fits. Values are trimmed, and NULLs left out.
class TypeSniffer {
 public:
  void Add(std::string_view value);
  CsvType Type() const;
  bool Seen() const { return seen_; }
  // As if this one had been given the values of `other` too.
  void Merge(const TypeSniffer& other);

 private:
  bool seen_ = false;
  bool boolean_ = true, bigint_ = true, decimal_ = true, number_ = true;
  bool inexact_integer_ = false;
  bool date_ = true, time_ = true, stamp_ = true, zoned_ = true, any_zoned_ = false;
  bool nanos_ = false, nanos_fit_ = true;
};

}  // namespace quixote::detail::csv
