"""Read a messy CSV file, check what the sniffer found, and write the cleaned rows as CSV and gzip."""
import csv
import gzip
from pathlib import Path
from tempfile import TemporaryDirectory

import quixote as qe

# An export from a spreadsheet: a byte order mark, semicolons, a quoted line break,
# "NA" for a missing number and a row that ends early.
messy = (
    "\ufeffcity;visits;opened;note\r\n"
    'Lisbon;12;2026-03-01;"window seat,\r\nplease"\r\n'
    "Porto;NA;2026-03-04;\r\n"
    "Braga;7;2026-03-09\r\n"
)

with TemporaryDirectory() as directory:
    source = Path(directory) / "visits.csv"
    source.write_bytes(messy.encode())
    visits = qe.scan_csv(source)
    print(visits.schema)

    clean = Path(directory) / "clean.csv"
    visits.filter(qe.col("visits").is_not_null()).sink_csv(clean)
    with clean.open(newline="") as file:
        rows = list(csv.reader(file))

    # A gzip file is read as it is inflated, whatever its name.
    packed = Path(directory) / "visits.csv.gz"
    packed.write_bytes(gzip.compress(messy.encode()))
    total = qe.sql(f"SELECT sum(visits) AS total FROM '{packed}'").to_arrow()

assert rows == [["city", "visits", "opened", "note"],
                ["Lisbon", "12", "2026-03-01", "window seat,\r\nplease"],
                ["Braga", "7", "2026-03-09", ""]]
assert total.to_pydict() == {"total": [19]}
print(rows)
