"""Random messy CSV files read by Quixote, by Python's csv module and by DuckDB with the same explicit options.

DuckDB sniffs a comment character unless told there is none, and its parallel reader refuses short rows beside
quoted line breaks, so it gets comment = '' and parallel = false. Once, 400 seeds (10,000 files) agreed in all three.

Every field is text here, so the three can be compared cell by cell. Quixote and DuckDB read with
allow_quoted_nulls=false: an unquoted empty field and the padding of a short row are NULL, a quoted empty field is '',
and their answers are compared with NULL kept apart. Only the comparison with Python's csv module, which has no NULL,
maps NULL to ''.
"""

import csv
import io
import os
import random

import duckdb
import pyarrow as pa
import pytest

import quixote as qe
from runtime_factory import make_runtime

ALPHABET = ["a", "b", "z", "0", "7", " ", "é", "日", ",", ";", "\t", "|", '"', "'", "\\", "\n", "\r\n", "\r", "#"]


def field(rng, delim, quote):
    """A field and how it is written: quoted when it needs to be, or now and then for no reason."""
    text = "".join(rng.choice(ALPHABET) for _ in range(rng.choice([0, 1, 2, 3, 5, 9])))
    needs = any(c in text for c in (delim, quote, "\n", "\r")) or text != text.strip() or text == ""
    if needs or rng.random() < 0.2:
        if text == "" and rng.random() < 0.5:
            return text, ""  # an empty field, unquoted
        return text, quote + text.replace(quote, quote + quote) + quote
    return text, text


def messy_file(rng):
    delim = rng.choice([",", ";", "\t", "|"])
    quote = rng.choice(['"', "'"])
    ending = rng.choice(["\n", "\r\n"])
    columns = rng.randint(1, 5)
    names = [f"c{i}" for i in range(columns)]
    lines = [delim.join(names)]
    for _ in range(rng.randint(0, 40)):
        width = columns if rng.random() < 0.85 else rng.randint(1, columns)  # some short rows
        cells = [field(rng, delim, quote) for _ in range(width)]
        written = delim.join(w for _, w in cells)
        # A row of one empty field is a blank line, which a reader skips; keep it out of the comparison.
        if written == "":
            continue
        lines.append(written)
    text = ending.join(lines) + (ending if rng.random() < 0.8 else "")
    return text, delim, quote, columns


def python_rows(text, delim, quote, columns):
    rows = []
    for row in csv.reader(io.StringIO(text, newline=""), delimiter=delim, quotechar=quote, doublequote=True,
                          strict=True):
        if not row:
            continue
        rows.append(tuple(row) + ("",) * (columns - len(row)))
    return rows[1:]


# More seeds for a longer run, as QUIXOTE_CSV_ORACLE_SEEDS=400. Pull requests run the first few.
SEEDS = int(os.environ.get("QUIXOTE_CSV_ORACLE_SEEDS", "8"))


def cells(table, columns):
    return [tuple(row) for row in zip(*(table.column(c).to_pylist() for c in range(columns)))]


def text_rows(table, columns):
    """Python's csv module has no NULL, so it is compared with NULL as ''."""
    return [tuple("" if v is None else v for v in row) for row in cells(table, columns)]


@pytest.mark.parametrize("seed", range(SEEDS))
def test_quixote_reads_random_files_as_python_and_duckdb_do(tmp_path, seed):
    rng = random.Random(seed)
    with make_runtime() as runtime, qe.Session(runtime) as session:
        for i in range(25):
            text, delim, quote, columns = messy_file(rng)
            path = tmp_path / f"f{i}.csv"
            path.write_bytes(text.encode())
            want = python_rows(text, delim, quote, columns)
            # A quoted empty field is '', and NULL is only an unquoted empty field or the padding of a short row.
            options = dict(delim=delim, quote=quote, escape=quote, header=True, all_varchar=True, null_padding=True,
                           allow_quoted_nulls=False)
            table = pa.table(session.scan_csv(path, **options).collect())
            assert text_rows(table, columns) == want, (seed, i, text)
            # A count needs no column, and comes from the first pass alone.
            counted = pa.table(session.scan_csv(path, **options).group_by([], [qe.count_rows().alias("n")])
                               .collect())["n"][0].as_py()
            assert counted == len(want), (seed, i, text)
            escaped = {"\t": "\\t"}.get(delim, delim).replace("'", "''")
            q = quote.replace("'", "''")
            relation = duckdb.sql(f"SELECT * FROM read_csv('{path}', delim = '{escaped}', quote = '{q}', "
                                  f"escape = '{q}', header = true, all_varchar = true, null_padding = true, "
                                  f"allow_quoted_nulls = false, strict_mode = false, parallel = false, comment = '')")
            # NULL apart from ''.
            assert cells(table, columns) == cells(relation.to_arrow_table(), columns), (seed, i, text)


def lenient_file(rng):
    """Text after closing quotes and quotes inside unquoted fields, as hand-edited files have."""
    columns = rng.randint(1, 4)
    lines = [",".join(f"c{i}" for i in range(columns))]
    for _ in range(rng.randint(1, 30)):
        cells = []
        for _ in range(columns):
            kind = rng.random()
            if kind < 0.3:
                # Not spaces alone after the quote: those do not count here, as in DuckDB, and Python keeps them.
                cells.append('"' + rng.choice(["a", "b,c", "x\ny", ""]) + '"' + rng.choice(["z", "1", "q q", " q"]))
            elif kind < 0.5:
                cells.append(rng.choice(["5\" tall", "a\"b", "it\"s"]))
            else:
                cells.append(rng.choice(["1", "ab", " c ", "日本"]))
        lines.append(",".join(cells))
    return "\n".join(lines) + "\n", columns


@pytest.mark.parametrize("seed", range(max(SEEDS // 2, 1)))
def test_lenient_reading_matches_python(tmp_path, seed):
    rng = random.Random(seed)
    with make_runtime() as runtime, qe.Session(runtime) as session:
        for i in range(25):
            text, columns = lenient_file(rng)
            path = tmp_path / f"l{i}.csv"
            path.write_bytes(text.encode())
            want = [tuple(row) + ("",) * (columns - len(row))
                    for row in csv.reader(io.StringIO(text, newline=""))][1:]
            got = text_rows(pa.table(session.scan_csv(path, delim=",", quote='"', escape='"', header=True,
                                                      all_varchar=True, strict_mode=False).collect()), columns)
            assert got == want, (seed, i, text)
