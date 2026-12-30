// SPDX-License-Identifier: MIT
// The CSV component of an installed SDK: ScanCsv, and read_csv and FROM 'file.csv' in SQL, also of gzip.
#include "quixote/csv.h"
#include "quixote/error.h"
#include "quixote/query.h"
#include "quixote/sql.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL: " #cond " at line " << __LINE__ << "\n"; return 1; } } while (0)

int main() {
  const auto path = std::filesystem::temp_directory_path() /
                    ("quixote-csv-consumer-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".csv");
  {
    std::ofstream out(path, std::ios::binary);
    out << "id,name\n1,\"ada, countess\"\n2,alan\n3,grace\n";
  }
  auto runtime = quixote::Runtime::Make({1, 1, 8 << 20});
  quixote::Session session(runtime, 4 << 20);
  const auto table = quixote::ScanCsv(session, path.string(), {}).Collect();
  CHECK(table.num_rows() == 3);
  CHECK(table.schema().fields.size() == 2);
  CHECK(table.schema().fields[0].type == quixote::Type::Int64);
  CHECK(table.schema().fields[1].name == "name");

  quixote::EnableCsvSql(session);
  CHECK(session.Sql("SELECT id FROM '" + path.string() + "' WHERE name LIKE 'a%'").Collect().num_rows() == 2);
  CHECK(session.Sql("SELECT * FROM read_csv('" + path.string() + "', header = false)").Collect().num_rows() == 4);
  std::filesystem::remove(path);

  // Gzip, which the SDK's private inflater reads: tests/fixtures/csv/plain.csv.gz.
  {
    static const unsigned char gzip[] = {
    0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0x25, 0xcc, 0x51, 0x0a, 0x83, 0x30,
    0x10, 0x45, 0xd1, 0xff, 0xac, 0x22, 0x0b, 0x78, 0x23, 0x93, 0x89, 0xa5, 0x74, 0x39, 0x83, 0x19,
    0x53, 0x21, 0x26, 0x12, 0xb5, 0xd0, 0xdd, 0x57, 0xe9, 0xf7, 0xe5, 0x9e, 0x25, 0xa1, 0xea, 0x6a,
    0xd8, 0xa7, 0xd6, 0x0d, 0x49, 0xbf, 0x98, 0x8b, 0x66, 0x17, 0xa0, 0x49, 0x7d, 0x69, 0x1f, 0x2b,
    0x3a, 0x19, 0x82, 0x0c, 0x0f, 0x08, 0xcb, 0x48, 0x1c, 0x88, 0x05, 0x47, 0x3f, 0xcd, 0x09, 0xb4,
    0x68, 0xf5, 0xc7, 0xd9, 0x97, 0x9a, 0xf1, 0xbc, 0x7b, 0xa4, 0x20, 0x14, 0x03, 0x66, 0x2d, 0xbb,
    0xb9, 0x88, 0xdc, 0xaf, 0xdb, 0xbf, 0xdb, 0xb6, 0x59, 0x07, 0xf1, 0x20, 0xb7, 0xc2, 0x7c, 0x11,
    0x24, 0xaf, 0xbf, 0xf2, 0x03, 0xcb, 0xeb, 0x95, 0xef, 0x81, 0x00, 0x00, 0x00,
    };
    const auto gz = std::filesystem::path(path).replace_extension(".csv.gz");
    std::ofstream(gz, std::ios::binary).write(reinterpret_cast<const char*>(gzip), sizeof gzip);
    const auto rows = quixote::ScanCsv(session, gz.string(), {}).Collect();
    CHECK(rows.num_rows() == 3 && rows.schema().fields.size() == 5);
    std::filesystem::remove(gz);
  }
  return 0;
}
