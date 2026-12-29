// SPDX-License-Identifier: MIT
#include "csv/values.h"
#include "c_locale.h"
#include "temporal.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace quixote::detail::csv {

namespace {

constexpr bool IsDigit(char c) { return c >= '0' && c <= '9'; }

char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool EqualsFolded(std::string_view text, std::string_view lower) {
  if (text.size() != lower.size()) return false;
  for (size_t i = 0; i < text.size(); ++i)
    if (Lower(text[i]) != lower[i]) return false;
  return true;
}

// Splits an optional sign off `text`, and checks that the rest is digits without a leading zero.
bool SignedDigits(std::string_view& text, bool& negative) {
  negative = false;
  if (!text.empty() && (text[0] == '-' || text[0] == '+')) {
    negative = text[0] == '-';
    text.remove_prefix(1);
  }
  if (text.empty() || (text[0] == '0' && text.size() > 1)) return false;
  for (char c : text)
    if (!IsDigit(c)) return false;
  return true;
}

// Fixed-width digits, all of them.
bool Fixed(std::string_view text, size_t at, size_t width, int& out) {
  if (at + width > text.size()) return false;
  int value = 0;
  for (size_t i = at; i < at + width; ++i) {
    if (!IsDigit(text[i])) return false;
    value = value * 10 + (text[i] - '0');
  }
  out = value;
  return true;
}

// HH:MM, with optional :SS and a fraction of 1 to 9 digits, all of `text`.
bool ParseClock(std::string_view text, Clock& out) {
  int hour = 0, minute = 0, second = 0;
  if (text.size() < 5 || !Fixed(text, 0, 2, hour) || text[2] != ':' || !Fixed(text, 3, 2, minute)) return false;
  if (hour > 23 || minute > 59) return false;
  int64_t fraction = 0;
  int digits = 0;
  if (text.size() > 5) {
    if (text[5] != ':' || !Fixed(text, 6, 2, second) || second > 59) return false;
    if (text.size() > 8) {
      if (text[8] != '.' || text.size() == 9 || text.size() > 18) return false;
      for (size_t i = 9; i < text.size(); ++i) {
        if (!IsDigit(text[i])) return false;
        fraction = fraction * 10 + (text[i] - '0');
        ++digits;
      }
    }
  }
  for (int i = digits; i < 9; ++i) fraction *= 10;
  out.nanos = ((int64_t{hour} * 60 + minute) * 60 + second) * 1'000'000'000 + fraction;
  out.digits = digits;
  return true;
}

constexpr double kExactPowers[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                   1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

}  // namespace

const char* TypeName(CsvType type) {
  switch (type) {
    case CsvType::kBoolean: return "BOOLEAN";
    case CsvType::kBigint: return "BIGINT";
    case CsvType::kDecimal: return "DECIMAL(38,0)";
    case CsvType::kDouble: return "DOUBLE";
    case CsvType::kDate: return "DATE";
    case CsvType::kTime: return "TIME";
    case CsvType::kTimestamp: return "TIMESTAMP";
    case CsvType::kTimestampNs: return "TIMESTAMP_NS";
    case CsvType::kTimestampTz: return "TIMESTAMP WITH TIME ZONE";
    case CsvType::kVarchar: return "VARCHAR";
  }
  return "VARCHAR";
}

bool ParseBoolean(std::string_view text, bool& out) {
  if (EqualsFolded(text, "true")) return out = true, true;
  if (EqualsFolded(text, "false")) return out = false, true;
  return false;
}

bool ParseBigint(std::string_view text, int64_t& out) {
  bool negative;
  if (!SignedDigits(text, negative) || text.size() > 19) return false;
  uint64_t value = 0;
  for (char c : text) value = value * 10 + static_cast<uint64_t>(c - '0');
  const uint64_t most = negative ? uint64_t{1} << 63 : (uint64_t{1} << 63) - 1;
  // 19 digits do not overflow 64 unsigned bits.
  if (value > most) return false;
  out = negative ? static_cast<int64_t>(0 - value) : static_cast<int64_t>(value);
  return true;
}

bool ParseDecimal38(std::string_view text, __int128& out) {
  bool negative;
  if (!SignedDigits(text, negative) || text.size() > 38) return false;
  __int128 value = 0;
  for (char c : text) value = value * 10 + (c - '0');
  out = negative ? -value : value;
  return true;
}

bool ParseDouble(std::string_view text, double& out, NumberShape* shape) {
  if (shape) *shape = {};
  std::string_view body = text;
  bool negative = false;
  if (!body.empty() && (body[0] == '-' || body[0] == '+')) {
    negative = body[0] == '-';
    body.remove_prefix(1);
  }
  // As the table has them: inf, -inf and nan, in any case.
  if (EqualsFolded(body, "inf")) {
    if (text[0] == '+') return false;
    out = negative ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
    return true;
  }
  if (EqualsFolded(body, "nan")) {
    if (body.size() != text.size()) return false;
    out = std::numeric_limits<double>::quiet_NaN();
    return true;
  }
  // digits [. digits] or . digits, then an optional exponent. The integer part has no leading zero, unless it is 0.
  size_t i = 0;
  const size_t int_begin = i;
  while (i < body.size() && IsDigit(body[i])) ++i;
  const size_t int_digits = i - int_begin;
  if (int_digits > 1 && body[int_begin] == '0') return false;
  size_t frac_digits = 0;
  bool point = false;
  if (i < body.size() && body[i] == '.') {
    point = true;
    ++i;
    const size_t frac_begin = i;
    while (i < body.size() && IsDigit(body[i])) ++i;
    frac_digits = i - frac_begin;
  }
  if (int_digits + frac_digits == 0) return false;
  bool exponent = false;
  int64_t exp_value = 0;
  if (i < body.size() && (body[i] == 'e' || body[i] == 'E')) {
    exponent = true;
    ++i;
    bool exp_negative = false;
    if (i < body.size() && (body[i] == '-' || body[i] == '+')) exp_negative = body[i++] == '-';
    const size_t exp_begin = i;
    // Saturates far beyond any exponent that a field's digits could cancel, so a huge one stays huge.
    while (i < body.size() && IsDigit(body[i])) {
      exp_value = std::min<int64_t>(exp_value * 10 + (body[i] - '0'), int64_t{1} << 50);
      ++i;
    }
    if (i == exp_begin) return false;
    if (exp_negative) exp_value = -exp_value;
  }
  if (i != body.size()) return false;
  const bool integer = !point && !exponent;

  // The digits of both parts as one string, with the point after `int_digits` of them. The value is M * 10^power,
  // where M is the number that up to 19 digits from the first nonzero one make. It is exact when the rest are zeros.
  const size_t frac_begin = int_begin + int_digits + (point ? 1 : 0);
  auto digit_at = [&](size_t k) { return body[k < int_digits ? int_begin + k : frac_begin + (k - int_digits)] - '0'; };
  const size_t all = int_digits + frac_digits;
  size_t k = 0;
  while (k < all && digit_at(k) == 0) ++k;
  const bool nonzero = k < all;
  uint64_t mantissa = 0;
  size_t j = k;
  for (; j < all && j - k < 19; ++j) mantissa = mantissa * 10 + static_cast<uint64_t>(digit_at(j));
  bool exact = true;
  for (size_t r = j; r < all && exact; ++r) exact = digit_at(r) == 0;
  const int64_t power = static_cast<int64_t>(int_digits) - static_cast<int64_t>(j) + exp_value;
  double value;
  if (exact && mantissa < (uint64_t{1} << 53) && power >= -22 && power <= 22) {
    // Both factors are exact doubles, so one operation rounds once (Clinger).
    value = static_cast<double>(mantissa);
    value = power < 0 ? value / kExactPowers[-power] : value * kExactPowers[power];
  } else if (!nonzero) {
    value = 0;
  } else {
    // The value is 0.D * 10^magnitude, where D are the digits from the first nonzero one. One that must overflow or
    // underflow to zero does not fit. The rest goes to strtod with that small exponent, never the one written: a
    // strtod may cut a huge exponent before zeros among the digits cancel it.
    const int64_t magnitude = static_cast<int64_t>(int_digits) - static_cast<int64_t>(k) + exp_value;
    if (magnitude > 309 || magnitude < -323) return false;
    size_t last = all;
    while (last > k && digit_at(last - 1) == 0) --last;
    // "0.", the digits, "e", at most four characters of magnitude and the NUL: on the stack unless the digits are many.
    const size_t length = 2 + (last - k) + 1 + 4 + 1;
    char small[160];
    std::string large;
    char* normal = small;
    if (length > sizeof(small)) {
      large.resize(length);
      normal = large.data();
    }
    char* out = normal;
    *out++ = '0';
    *out++ = '.';
    for (size_t d = k; d < last; ++d) *out++ = static_cast<char>('0' + digit_at(d));
    *out++ = 'e';
    out = std::to_chars(out, normal + length - 1, magnitude).ptr;
    *out = '\0';
    char* stop = nullptr;
    value = CNumericLocale::Get().ToDouble(normal, &stop);
  }
  if (negative) value = -std::fabs(value);
  if (!std::isfinite(value) || (value == 0 && nonzero)) return false;
  if (shape) {
    shape->integer = integer;
    if (integer) {
      // An integer that the double does not hold exactly.
      __int128 whole;
      if (int_digits > 38) {
        shape->inexact_integer = true;
      } else {
        whole = 0;
        for (size_t k = int_begin; k < int_begin + int_digits; ++k) whole = whole * 10 + (body[k] - '0');
        const double magnitude = std::fabs(value);
        shape->inexact_integer = magnitude >= 0x1p127 || static_cast<__int128>(magnitude) != whole;
      }
    }
  }
  out = value;
  return true;
}

bool ParseDate(std::string_view text, int32_t& out) {
  int year, month, day;
  if (text.size() != 10 || !Fixed(text, 0, 4, year) || text[4] != '-' || !Fixed(text, 5, 2, month) || text[7] != '-' ||
      !Fixed(text, 8, 2, day))
    return false;
  if (year < 1 || month < 1 || month > 12 || day < 1 || day > DaysInMonth(year, month)) return false;
  out = static_cast<int32_t>(DaysFromCivil(year, month, day));
  return true;
}

bool ParseTime(std::string_view text, Clock& out) { return ParseClock(text, out); }

bool ParseStamp(std::string_view text, Stamp& out) {
  int32_t days;
  if (text.size() < 10 || !ParseDate(text.substr(0, 10), days)) return false;
  out = {};
  if (text.size() == 10) {
    out.seconds = int64_t{days} * 86400;
    out.date_only = true;
    return true;
  }
  if (text[10] != ' ' && text[10] != 'T') return false;
  std::string_view rest = text.substr(11);
  // The clock runs to the zone, if there is one.
  size_t clock_end = 0;
  while (clock_end < rest.size() && (IsDigit(rest[clock_end]) || rest[clock_end] == ':' || rest[clock_end] == '.'))
    ++clock_end;
  Clock clock;
  if (!ParseClock(rest.substr(0, clock_end), clock)) return false;
  std::string_view zone = rest.substr(clock_end);
  int64_t offset = 0;
  if (!zone.empty()) {
    out.zoned = true;
    if (zone == "Z") {
    } else if (zone[0] == '+' || zone[0] == '-') {
      int hours = 0, minutes = 0;
      if (!Fixed(zone, 1, 2, hours) || hours > 23) return false;
      if (zone.size() == 3) {
      } else if (zone.size() == 5 && Fixed(zone, 3, 2, minutes)) {
      } else if (zone.size() == 6 && zone[3] == ':' && Fixed(zone, 4, 2, minutes)) {
      } else {
        return false;
      }
      if (minutes > 59) return false;
      offset = (int64_t{hours} * 60 + minutes) * 60 * (zone[0] == '-' ? -1 : 1);
    } else {
      return false;
    }
  }
  out.seconds = int64_t{days} * 86400 + clock.nanos / 1'000'000'000 - offset;
  out.nanos = clock.nanos % 1'000'000'000;
  out.digits = clock.digits;
  return true;
}

bool StampMicros(const Stamp& stamp, int64_t& out) {
  if (stamp.digits > 6) return false;
  out = stamp.seconds * 1'000'000 + stamp.nanos / 1000;
  return true;
}

bool StampNanos(const Stamp& stamp, int64_t& out) {
  const __int128 value = __int128{stamp.seconds} * 1'000'000'000 + stamp.nanos;
  if (value < std::numeric_limits<int64_t>::min() || value > std::numeric_limits<int64_t>::max()) return false;
  out = static_cast<int64_t>(value);
  return true;
}

bool IsNullToken(std::string_view text) {
  return text == "NA" || text == "N/A" || text == "NULL" || text == "null" || text == "None";
}

std::string_view TrimSpaces(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
  return text;
}

bool Fits(std::string_view value, CsvType type) {
  switch (type) {
    case CsvType::kBoolean: {
      bool flag;
      return ParseBoolean(value, flag);
    }
    case CsvType::kBigint: {
      int64_t integer;
      return ParseBigint(value, integer);
    }
    case CsvType::kDecimal: {
      __int128 wide;
      return ParseDecimal38(value, wide);
    }
    case CsvType::kDouble: {
      double number;
      NumberShape shape;
      return ParseDouble(value, number, &shape) && !shape.inexact_integer;
    }
    case CsvType::kDate: {
      int32_t days;
      return ParseDate(value, days);
    }
    case CsvType::kTime: {
      Clock clock;
      return ParseTime(value, clock) && clock.digits <= 6;
    }
    case CsvType::kTimestamp:
    case CsvType::kTimestampTz: {
      Stamp stamp;
      int64_t ticks;
      return ParseStamp(value, stamp) && stamp.zoned == (type == CsvType::kTimestampTz) && StampMicros(stamp, ticks);
    }
    case CsvType::kTimestampNs: {
      Stamp stamp;
      int64_t ticks;
      return ParseStamp(value, stamp) && !stamp.zoned && StampNanos(stamp, ticks);
    }
    case CsvType::kVarchar:
      return true;
  }
  return false;
}

void TypeSniffer::Add(std::string_view value) {
  seen_ = true;
  bool flag;
  if (boolean_) boolean_ = ParseBoolean(value, flag);
  int64_t integer;
  if (bigint_) bigint_ = ParseBigint(value, integer);
  __int128 wide;
  if (decimal_) decimal_ = ParseDecimal38(value, wide);
  if (number_) {
    double number;
    NumberShape shape;
    number_ = ParseDouble(value, number, &shape);
    inexact_integer_ = inexact_integer_ || (number_ && shape.inexact_integer);
  }
  int32_t days;
  if (date_) date_ = ParseDate(value, days);
  if (time_) {
    Clock clock;
    time_ = ParseTime(value, clock) && clock.digits <= 6;
  }
  if (stamp_) {
    Stamp stamp;
    stamp_ = ParseStamp(value, stamp);
    if (stamp_) {
      any_zoned_ = any_zoned_ || stamp.zoned;
      zoned_ = zoned_ && stamp.zoned;
      nanos_ = nanos_ || stamp.digits > 6;
      int64_t ticks;
      nanos_fit_ = nanos_fit_ && StampNanos(stamp, ticks);
    }
  }
}

void TypeSniffer::Merge(const TypeSniffer& other) {
  if (!other.seen_) return;
  if (!seen_) {
    *this = other;
    return;
  }
  // What every value fits, of both; and what any value was, of either.
  boolean_ &= other.boolean_, bigint_ &= other.bigint_, decimal_ &= other.decimal_, number_ &= other.number_;
  date_ &= other.date_, time_ &= other.time_, stamp_ &= other.stamp_, zoned_ &= other.zoned_;
  nanos_fit_ &= other.nanos_fit_;
  inexact_integer_ |= other.inexact_integer_, any_zoned_ |= other.any_zoned_, nanos_ |= other.nanos_;
}

CsvType TypeSniffer::Type() const {
  if (!seen_) return CsvType::kVarchar;
  if (boolean_) return CsvType::kBoolean;
  if (bigint_) return CsvType::kBigint;
  if (decimal_) return CsvType::kDecimal;
  // A double holds a decimal number as the nearest double, but an integer only while it is exact.
  if (number_ && !inexact_integer_) return CsvType::kDouble;
  if (date_) return CsvType::kDate;
  if (time_) return CsvType::kTime;
  if (stamp_) {
    if (zoned_) return nanos_ ? CsvType::kVarchar : CsvType::kTimestampTz;
    if (any_zoned_) return CsvType::kVarchar;
    if (nanos_) return nanos_fit_ ? CsvType::kTimestampNs : CsvType::kVarchar;
    return CsvType::kTimestamp;
  }
  return CsvType::kVarchar;
}

}  // namespace quixote::detail::csv
