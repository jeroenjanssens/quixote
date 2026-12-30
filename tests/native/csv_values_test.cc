// SPDX-License-Identifier: MIT
#include "check.h"
#include "csv/text.h"
#include "csv/values.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <random>
#include <string>

using namespace quixote::detail::csv;

namespace {

CsvType Sniff(std::initializer_list<std::string_view> values) {
  TypeSniffer sniffer;
  for (auto value : values) sniffer.Add(value);
  return sniffer.Type();
}

bool Double(std::string_view text, double& out) { return ParseDouble(text, out); }

// UTF-8 the slow way: decode each code point and reject what the standard does.
size_t NaiveValidPrefix(std::string_view text) {
  size_t i = 0;
  while (i < text.size()) {
    const auto c = static_cast<unsigned char>(text[i]);
    size_t length = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!length || i + length > text.size()) return i;
    uint32_t point = length == 1 ? c : c & (0x7F >> length);
    for (size_t k = 1; k < length; ++k) {
      const auto next = static_cast<unsigned char>(text[i + k]);
      if ((next >> 6) != 2) return i;
      point = point << 6 | (next & 0x3F);
    }
    const uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
    if (point < least[length] || point > 0x10FFFF || (point >= 0xD800 && point <= 0xDFFF)) return i;
    i += length;
  }
  return text.size();
}

}  // namespace

int main() {
  // The short ways take only what the general ones take, with the same value, and do take the usual numbers.
  {
    std::mt19937_64 random(11);
    size_t integers = 0, decimals = 0;
    for (int round = 0; round < 400'000; ++round) {
      std::string text;
      const size_t size = random() % 19;
      for (size_t i = 0; i < size; ++i) text += random() % 12 ? char('0' + random() % 10) : "-+.. e"[random() % 6];
      if (random() % 4 == 0) text = std::to_string(int64_t(random()) >> (random() % 64));
      int64_t a = 0, b = 0;
      if (ParseShortInteger(text, a)) CHECK(++integers && ParseBigint(text, b) && a == b);
      double x = 0, y = 0;
      NumberShape shape;
      if (ParseShortDecimal(text, x))
        CHECK(++decimals && ParseDouble(text, y, &shape) && !shape.inexact_integer && x == y && std::signbit(x) == std::signbit(y));
    }
    CHECK(integers > 50'000 && decimals > 100'000);
    int64_t whole;
    double number;
    CHECK(ParseShortInteger("-42", whole) && whole == -42 && ParseShortDecimal("59.83", number) && number == 59.83);
    for (const char* text : {"", "-", ".", "-.5", ".5", "01", "00.5", "1.2.3", "+1", "1e5", "1234567890123456"})
      CHECK(!ParseShortDecimal(text, number) && !(text[0] != '.' && ParseShortInteger(text, whole)));
  }
  int64_t integer = 0;
  CHECK(ParseBigint("0", integer) && integer == 0);
  CHECK(ParseBigint("-0", integer) && integer == 0);
  CHECK(ParseBigint("+5", integer) && integer == 5);
  CHECK(ParseBigint("9223372036854775807", integer) && integer == INT64_MAX);
  CHECK(ParseBigint("-9223372036854775808", integer) && integer == INT64_MIN);
  for (std::string_view bad : {"9223372036854775808", "-9223372036854775809", "01234", "", "-", "1.0", "1e3", " 1", "１"})
    CHECK(!ParseBigint(bad, integer));
  __int128 wide = 0;
  CHECK(ParseDecimal38("9223372036854775808", wide) && wide == (__int128{1} << 63));
  CHECK(ParseDecimal38("-99999999999999999999999999999999999999", wide));
  CHECK(!ParseDecimal38("100000000000000000000000000000000000000", wide));
  CHECK(!ParseDecimal38("00", wide));

  bool flag = false;
  CHECK(ParseBoolean("TRUE", flag) && flag);
  CHECK(ParseBoolean("False", flag) && !flag);
  for (std::string_view bad : {"t", "yes", "1", "truee", ""}) CHECK(!ParseBoolean(bad, flag));

  // Doubles: what a double holds, never a value that overflows, or that underflows to zero from a nonzero text.
  double number = 0;
  CHECK(Double("12.5", number) && number == 12.5);
  CHECK(Double("-0.25", number) && number == -0.25);
  CHECK(Double("0.5", number) && Double("-0.5", number) && Double(".5", number) && Double("5.", number));
  CHECK(Double("1e3", number) && number == 1000);
  CHECK(Double("0e0", number) && number == 0);
  CHECK(Double("0.000", number) && number == 0);
  CHECK(Double("-0", number) && number == 0 && std::signbit(number));
  CHECK(Double("inf", number) && std::isinf(number) && number > 0);
  CHECK(Double("-INF", number) && std::isinf(number) && number < 0);
  CHECK(Double("NaN", number) && std::isnan(number));
  CHECK(Double("1.7976931348623157e308", number) && number == 1.7976931348623157e308);
  CHECK(Double("4.9e-324", number) && number > 0);
  for (std::string_view bad : {"1e400", "-1e400", "1e-400", "00.5", "01", "01.5", "1e", "e5", ".", "1.2.3", "1,5", "",
                               "+", "infinity", "0x10", "1e+", " 1", "-nan", "+nan", "+inf"})
    CHECK(!Double(bad, number));
  CHECK(Double("1e0000003", number) && number == 1000);
  // A huge exponent that zeros in the digits could cancel, were it cut short.
  CHECK(!Double("0." + std::string(123455, '0') + "1e1234567", number));
  CHECK(!Double("1" + std::string(123456, '0') + "e-1234567", number));
  // A strtod that cuts the exponent at 19999 would read this as 1e8.
  CHECK(!Double("0." + std::string(19990, '0') + "1e1234567", number));
  CHECK(!Double("1" + std::string(19990, '0') + "e-1234567", number));
  CHECK(Double("0e99999999", number) && number == 0);
  CHECK(Double("0." + std::string(30000, '0') + "1e30001", number) && number == 1);
  CHECK(Double("1" + std::string(400, '0') + "e-400", number) && number == 1);
  {
    NumberShape shape;
    CHECK(ParseDouble("9007199254740992", number, &shape) && shape.integer && !shape.inexact_integer);
    CHECK(ParseDouble("9007199254740993", number, &shape) && shape.integer && shape.inexact_integer);
    CHECK(ParseDouble("12345678901234567890", number, &shape) && shape.inexact_integer);
    CHECK(ParseDouble("9007199254740993.0", number, &shape) && !shape.integer);
    CHECK(ParseDouble("1e3", number, &shape) && !shape.integer);
  }
  // Against strtod on random decimal texts, which all have valid syntax.
  std::mt19937_64 random(20261229);
  for (int round = 0; round < 200000; ++round) {
    std::string text;
    if (random() % 4 == 0) text += '-';
    const int int_digits = static_cast<int>(random() % 22);
    for (int i = 0; i < int_digits; ++i) text += static_cast<char>('0' + (i == 0 && int_digits > 1 ? 1 + random() % 9 : random() % 10));
    const int frac_digits = static_cast<int>(random() % 22);
    if (frac_digits || int_digits == 0) {
      text += '.';
      for (int i = 0; i < frac_digits || (int_digits == 0 && i == 0); ++i) text += static_cast<char>('0' + random() % 10);
    }
    if (random() % 3 == 0) {
      text += 'e';
      text += std::to_string(static_cast<int>(random() % 700) - 350);
    }
    const double expected = std::strtod(text.c_str(), nullptr);
    bool nonzero = false;
    for (char c : text) {
      if (c == 'e') break;
      nonzero = nonzero || (c >= '1' && c <= '9');
    }
    const bool fits = std::isfinite(expected) && !(expected == 0 && nonzero);
    const bool parsed = Double(text, number);
    if (parsed != fits || (parsed && std::memcmp(&number, &expected, sizeof number) != 0))
      std::fprintf(stderr, "%s: %d %.17g vs %d %.17g\n", text.c_str(), parsed, number, fits, expected);
    CHECK(parsed == fits);
    CHECK(!parsed || std::memcmp(&number, &expected, sizeof number) == 0);
  }
  // Every double printed shortest-ish reads back as itself.
  for (int round = 0; round < 100000; ++round) {
    uint64_t bits = random();
    double value;
    std::memcpy(&value, &bits, sizeof value);
    if (!std::isfinite(value) || value == 0) continue;
    char text[64];
    std::snprintf(text, sizeof text, "%.17g", value);
    CHECK(Double(text, number) && number == value);
  }

  // Dates, times and timestamps.
  int32_t days = 0;
  CHECK(ParseDate("1970-01-01", days) && days == 0);
  CHECK(ParseDate("2000-02-29", days));
  CHECK(ParseDate("0001-01-01", days) && ParseDate("9999-12-31", days));
  for (std::string_view bad : {"2023-02-29", "0000-01-01", "2024-13-01", "2024-1-01", "2024/01/02", "2024-01-02 "})
    CHECK(!ParseDate(bad, days));
  Clock clock;
  CHECK(ParseTime("03:04", clock) && clock.nanos == (3 * 60 + 4) * 60 * int64_t{1'000'000'000});
  CHECK(ParseTime("23:59:59.5", clock) && clock.digits == 1);
  CHECK(ParseTime("00:00:00.123456789", clock) && clock.nanos == 123456789 && clock.digits == 9);
  for (std::string_view bad : {"24:00", "3:04", "03:60", "03:04:60", "03:04:05.", "03:04:05.1234567890", "03:04:5"})
    CHECK(!ParseTime(bad, clock));
  Stamp stamp;
  int64_t ticks = 0;
  CHECK(ParseStamp("2024-01-02", stamp) && stamp.date_only && StampMicros(stamp, ticks));
  CHECK(ParseStamp("2024-01-02 03:04:05.123456", stamp) && StampMicros(stamp, ticks) && ticks == 1704164645123456);
  CHECK(ParseStamp("2024-01-02T03:04:05Z", stamp) && stamp.zoned && StampMicros(stamp, ticks) && ticks == 1704164645000000);
  CHECK(ParseStamp("2024-01-02 04:34:05+01:30", stamp) && StampMicros(stamp, ticks) && ticks == 1704164645000000);
  CHECK(ParseStamp("2024-01-02 03:04:05+00", stamp) && ParseStamp("2024-01-02 05:04:05+0200", stamp));
  CHECK(ParseStamp("2024-01-02 03:04:05-05", stamp) && StampMicros(stamp, ticks) && ticks == 1704182645000000);
  CHECK(ParseStamp("2024-01-02 03:04:05.123456789", stamp) && !StampMicros(stamp, ticks) && StampNanos(stamp, ticks) &&
        ticks == 1704164645123456789);
  CHECK(ParseStamp("1500-01-01 00:00:00.1234567", stamp) && !StampNanos(stamp, ticks));
  for (std::string_view bad : {"2024-01-02 ", "2024-01-02X03:04", "2024-01-02 03:04+1", "2024-01-02 03:04 Z", "2024-01-02Z"})
    CHECK(!ParseStamp(bad, stamp));

  // The first type of the table that every value fits.
  CHECK(Sniff({"true", "FALSE"}) == CsvType::kBoolean);
  CHECK(Sniff({"1", "-2", "+5"}) == CsvType::kBigint);
  CHECK(Sniff({"1", "9223372036854775808"}) == CsvType::kDecimal);
  CHECK(Sniff({"1", "2.5", "inf"}) == CsvType::kDouble);
  CHECK(Sniff({"9007199254740993", "0.5"}) == CsvType::kVarchar);
  CHECK(Sniff({"123456789012345678901234567890123456789"}) == CsvType::kVarchar);
  CHECK(Sniff({"01234", "1"}) == CsvType::kVarchar);
  CHECK(Sniff({"2024-01-02", "1999-12-31"}) == CsvType::kDate);
  CHECK(Sniff({"03:04", "23:59:59.5"}) == CsvType::kTime);
  CHECK(Sniff({"2024-01-02", "2024-01-02 03:04:05"}) == CsvType::kTimestamp);
  CHECK(Sniff({"2024-01-02 03:04:05.1", "2024-01-02 03:04:05.123456789"}) == CsvType::kTimestampNs);
  CHECK(Sniff({"2024-01-02 03:04:05Z", "2024-01-02 03:04:05+01"}) == CsvType::kTimestampTz);
  CHECK(Sniff({"2024-01-02 03:04:05Z", "2024-01-02 03:04:05"}) == CsvType::kVarchar);
  CHECK(Sniff({"2024-01-02 03:04:05Z", "2024-01-02"}) == CsvType::kVarchar);
  CHECK(Sniff({"1", "x"}) == CsvType::kVarchar);
  CHECK(Sniff({"1500-01-01 00:00:00", "2024-01-02 03:04:05.123456789"}) == CsvType::kVarchar);
  CHECK(Sniff({"2024-01-02 03:04:05.1234567Z"}) == CsvType::kVarchar);
  CHECK(Sniff({"03:04:05.1234567"}) == CsvType::kVarchar);
  CHECK(Sniff({"1.5", "-nan"}) == CsvType::kVarchar);
  CHECK(Sniff({}) == CsvType::kVarchar);
  // The fixture types.csv, column by column.
  CHECK(Sniff({"true", "false", "TRUE"}) == CsvType::kBoolean);
  CHECK(Sniff({"5", "-9223372036854775808", "9223372036854775807"}) == CsvType::kBigint);

  // UTF-8.
  CHECK(IsValidUtf8("ädä 日本 🦆 plain ascii text"));
  for (std::string_view bad : {"caf\xe9", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe6\x97", "\x80", "\xff"})
    CHECK(!IsValidUtf8(bad));
  for (int round = 0; round < 200000; ++round) {
    std::string text;
    const size_t length = random() % 24;
    for (size_t k = 0; k < length; ++k) {
      const uint64_t pick = random() % 8;
      text += static_cast<char>(pick < 4 ? 'a' + random() % 26 : pick < 6 ? 0x80 + random() % 64 : 0xC0 + random() % 64);
    }
    CHECK(IsValidUtf8(text) == (NaiveValidPrefix(text) == text.size()));
  }
  {
    std::string out;
    AppendLatin1AsUtf8("caf\xe9 \xff", out);
    CHECK(out == "caf\xc3\xa9 \xc3\xbf");
  }

  CHECK(IsNullToken("NA") && IsNullToken("N/A") && IsNullToken("NULL") && IsNullToken("null") && IsNullToken("None"));
  CHECK(!IsNullToken("nan") && !IsNullToken("na") && !IsNullToken(""));
  CHECK(TrimSpaces(" \t1.5 ") == "1.5");
}
