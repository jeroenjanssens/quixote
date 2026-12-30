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

constexpr bool IsSpace(char c) { return c == ' ' || c == '\t'; }

// The usual integers and decimals, in one pass: at most 15 digits, with a minus sign or not. False says nothing about
// the text, which then goes to ParseBigint or ParseDouble. What these take, those take too, with the same value.
inline bool ParseShortInteger(std::string_view text, int64_t& out) {
  const bool negative = !text.empty() && text[0] == '-';
  if (negative) text.remove_prefix(1);
  if (text.empty() || text.size() > 15 || (text[0] == '0' && text.size() > 1)) return false;
  int64_t value = 0;
  for (const char c : text) {
    const auto digit = static_cast<unsigned char>(c - '0');
    if (digit > 9) return false;
    value = value * 10 + digit;
  }
  out = negative ? -value : value;
  return true;
}
inline bool ParseShortDecimal(std::string_view text, double& out) {
  static constexpr double kPowers[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15};
  const bool negative = !text.empty() && text[0] == '-';
  if (negative) text.remove_prefix(1);
  // A digit first, and no zero before another digit.
  if (text.empty() || text.size() > 16 || (text[0] == '0' && text.size() > 1 && text[1] != '.')) return false;
  int64_t value = 0;
  size_t point = text.size();
  for (size_t i = 0; i < text.size(); ++i) {
    const auto digit = static_cast<unsigned char>(text[i] - '0');
    if (digit <= 9) {
      value = value * 10 + digit;
    } else if (text[i] == '.' && i && point == text.size()) {
      point = i;
    } else {
      return false;
    }
  }
  const size_t places = point == text.size() ? 0 : text.size() - point - 1;
  if (text.size() - (point != text.size()) > 15) return false;
  // Both numbers are exact doubles, so the division rounds once.
  const double size = static_cast<double>(value) / kPowers[places];
  out = negative ? -size : size;
  return true;
}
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
