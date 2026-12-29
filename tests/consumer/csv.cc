// SPDX-License-Identifier: MIT
// The CSV component of an installed SDK: ScanCsv, and read_csv and FROM 'file.csv' in SQL.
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
  return 0;
}
