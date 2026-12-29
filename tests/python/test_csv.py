"""What a Python program relies on when it reads CSV: scan_csv's options, SQL on a CSV file, and the errors."""

import subprocess
import sys

import pyarrow as pa
import pytest

import quixote as qe
from runtime_factory import make_runtime


def table(query):
    return pa.table(query.collect())


def test_scan_csv_sniffs_and_takes_options(tmp_path):
    path = tmp_path / "people.csv"
    path.write_text('id;name;score\n1;Ann;12.5\n2;"Bo; Jr.";\n3;NA;7\n')
    with make_runtime() as runtime, qe.Session(runtime) as session:
        got = table(session.scan_csv(path))
        assert got.schema == pa.schema([("id", pa.int64()), ("name", pa.string()), ("score", pa.float64())])
        assert got.to_pydict() == {"id": [1, 2, 3], "name": ["Ann", "Bo; Jr.", "NA"], "score": [12.5, None, 7.0]}

        got = table(session.scan_csv(str(path), delim=";", header=False, all_varchar=True))
        assert got.column_names == ["column0", "column1", "column2"]
        assert got.column(0).to_pylist() == ["id", "1", "2", "3"]

        got = table(session.scan_csv(path, types={"id": "VARCHAR"}, nullstr=["NA", ""]))
        assert got.to_pydict() == {"id": ["1", "2", "3"], "name": ["Ann", "Bo; Jr.", None], "score": [12.5, None, 7.0]}

        # A filter can skip a value that does not fit, in a column it does not need.
        bad = tmp_path / "bad.csv"
        bad.write_text("a,b\n1,oops\n7,70\n")
        query = session.scan_csv(bad, types={"b": "BIGINT"})
        assert table(query.filter(qe.col("a") > 5)).to_pydict() == {"a": [7], "b": [70]}
        with pytest.raises(ValueError, match="line 2, column b: 'oops' is not a BIGINT"):
            query.collect()


def test_scan_csv_takes_every_option(tmp_path):
    path = tmp_path / "t.txt"
    path.write_text("# note\n'a'|'b'\n'1'|'x''y'\n'2'|''\n'3'\n")
    with make_runtime() as runtime, qe.Session(runtime) as session:
        query = session.scan_csv(path, sep="|", quote="'", escape="'", comment="#", header=True, nullstr="",
                                 allow_quoted_nulls=False, strict_mode=True, null_padding=True, encoding="utf-8",
                                 sample_size=-1, max_line_size=1000)
        assert table(query).to_pydict() == {"a": [1, 2, 3], "b": ["x'y", "", None]}
        with pytest.raises(ValueError, match="line 5 has 1 field"):
            session.scan_csv(path, sep="|", quote="'", comment="#", null_padding=False).collect()


def test_scan_csv_refuses_options_that_cannot_be(tmp_path):
    path = tmp_path / "t.csv"
    path.write_text("a\n1\n")
    with make_runtime() as runtime, qe.Session(runtime) as session:
        with pytest.raises(ValueError, match="scan_csv has no option 'delimiter'"):
            session.scan_csv(path, delimiter=",")
        with pytest.raises(ValueError, match="scan_csv's delim takes one character"):
            session.scan_csv(path, delim=",,")
        with pytest.raises(ValueError, match="'NUMBER' for column 'a' is not a type"):
            session.scan_csv(path, types={"a": "NUMBER"})
        with pytest.raises(ValueError, match="cannot read column 'a' as"):
            session.scan_csv(path, types={"a": "INTEGER"})
        with pytest.raises(ValueError, match="scan_csv's header takes TRUE or FALSE"):
            session.scan_csv(path, header="yes")
        with pytest.raises(TypeError):
            session.scan_csv(path, header=1.5)
        with pytest.raises(OSError, match="missing.csv"):
            session.scan_csv(tmp_path / "missing.csv")


def test_sql_reads_csv_files(tmp_path):
    path = tmp_path / "t.csv"
    path.write_text("k,v\n1,a\n2,b\n")
    other = tmp_path / "t2.tsv"
    other.write_text("k\tv\n3\tc\n")
    with make_runtime() as runtime, qe.Session(runtime) as session:
        assert table(session.sql(f"SELECT * FROM '{path}' ORDER BY k")).to_pydict() == {"k": [1, 2], "v": ["a", "b"]}
        got = session.sql(f"SELECT v FROM read_csv('{other}', delim = '\\t', header = true)")
        assert table(got).to_pydict() == {"v": ["c"]}
        both = session.sql(f"SELECT count(*) AS n FROM read_csv(['{path}', '{other}'])")
        assert table(both).to_pydict() == {"n": [3]}
        with pytest.raises(ValueError, match="read_csv has no option 'colour'"):
            session.sql(f"SELECT * FROM read_csv('{path}', colour = 'red')").collect()


@pytest.mark.skipif(sys.platform == "win32", reason="Windows has no /dev/stdin")
def test_sql_reads_standard_input_from_a_regular_file(tmp_path):
    # As in `program < data.csv`: standard input is then a regular file without an extension, and still CSV.
    path = tmp_path / "data"
    path.write_text("k,v\n1,a\n2,b\n")
    program = "import quixote as qe, pyarrow as pa; print(pa.table(qe.sql(\"SELECT sum(k) AS s FROM '/dev/stdin'\").collect())['s'][0])"
    with open(path, "rb") as stdin:
        done = subprocess.run([sys.executable, "-c", program], stdin=stdin, capture_output=True, text=True, timeout=60)
    assert done.returncode == 0, done.stderr
    assert done.stdout.strip() == "3"


def test_from_path_reads_parquet_by_its_content_under_any_name(tmp_path):
    parquet = pytest.importorskip("pyarrow.parquet")
    path = tmp_path / "donn\u00e9es.txt"
    parquet.write_table(pa.table({"x": [1, 2]}), path)
    with make_runtime() as runtime, qe.Session(runtime) as session:
        try:
            got = table(session.sql(f"SELECT sum(x) AS s FROM '{path}'"))
        except NotImplementedError:
            pytest.skip("built without Parquet")
        assert got.to_pydict() == {"s": [3]}


def test_scan_csv_on_the_default_session(tmp_path):
    path = tmp_path / "t.csv"
    path.write_text("x\n1\n2\n")
    assert table(qe.scan_csv(path).group_by([], [qe.count_rows().alias("n")])).to_pydict() == {"n": [2]}
