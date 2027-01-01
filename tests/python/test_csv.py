"""What a Python program relies on when it reads and writes CSV: scan_csv's and sink_csv's options, SQL on a CSV
file, and the errors."""

import csv
import gzip
import hashlib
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
        # A line break in the dialect would make the rows depend on where the chunks of a parallel read begin.
        for name in ["delim", "quote", "escape", "comment"]:
            for character in ["\n", "\r"]:
                with pytest.raises(ValueError, match=f"CSV's {name} cannot be a line break"):
                    session.scan_csv(path, **{name: character})
        with pytest.raises(ValueError, match="delim and sep are the same option"):
            session.scan_csv(path, delim=";", sep=",")
        with pytest.raises(OSError, match="missing.csv"):
            session.scan_csv(tmp_path / "missing.csv")


def test_scan_csv_reads_a_glob_and_a_directory(tmp_path):
    # As scan_parquet does: a directory gives its .csv files, a glob its matches, both sorted by path.
    folder = tmp_path / "parts"
    folder.mkdir()
    (folder / "b.csv").write_text("k,v\n3,c\n")
    (folder / "a.csv").write_text("k,v\n1,a\n2,b\n")
    (folder / "notes.txt").write_text("not a part\n")
    with make_runtime() as runtime, qe.Session(runtime) as session:
        for source in (folder, str(folder / "*.csv"), [folder / "a.csv", str(folder / "b*.csv")]):
            assert table(session.scan_csv(source)).to_pydict() == {"k": [1, 2, 3], "v": ["a", "b", "c"]}
        empty = tmp_path / "empty"
        empty.mkdir()
        with pytest.raises(OSError, match="no .csv files"):
            session.scan_csv(empty)


def test_a_sort_of_a_compressed_file_can_use_as_much_memory_as_one_of_a_plain_file(tmp_path):
    plain, packed = tmp_path / "t.csv", tmp_path / "t.csv.gz"
    plain.write_text("h\n" + "".join(f"{hashlib.md5(str(i).encode()).hexdigest()}\n" for i in range(300_000)))
    packed.write_bytes(gzip.compress(plain.read_bytes(), 1))
    session = qe.Session(make_runtime(cpu_threads=2, memory_limit="96 MiB", spill_directory=tmp_path))
    for path in (plain, packed):
        result = session.sql(f"SELECT h FROM '{path}' ORDER BY h").collect(profile=True)
        assert pa.table(result).num_rows == 300_000
        # More than the quarter with which it begins.
        assert result.profile.memory_limit > 24 << 20, path.name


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


def test_sink_csv_reads_back_with_the_csv_module(tmp_path):
    path = tmp_path / "out.csv"
    texts = ["plain", "x,y", 'q"q', "a\nb", "c\rd", "", None, " lead", "trail ", "caf\u00e9"]
    with make_runtime() as runtime, qe.Session(runtime) as session:
        session.from_arrow(pa.table({"i": list(range(len(texts))), "s": texts})).sink_csv(path)
    with open(path, newline="", encoding="utf-8") as file:
        rows = list(csv.reader(file))
    # The csv module reads NULL and an empty text alike; the bytes tell them apart.
    assert rows == [["i", "s"]] + [[str(i), text or ""] for i, text in enumerate(texts)]
    assert b'5,""\n6,\n' in path.read_bytes()


def test_sink_csv_takes_its_options(tmp_path):
    path = tmp_path / "out.tsv"
    with make_runtime() as runtime, qe.Session(runtime) as session:
        query = session.sql("SELECT 1 AS a, 'x,y' AS b")
        query.sink_csv(path, delim="\t", header=False)
        assert path.read_text() == "1\tx,y\n"
        # As scan_csv and COPY take it, the text \t is a tab.
        query.sink_csv(path, delim=r"\t", header=False, overwrite=True)
        assert path.read_text() == "1\tx,y\n"
        # A file that is there stays unless the write may overwrite it.
        with pytest.raises(OSError):
            query.sink_csv(path, sep="|")
        assert path.read_text() == "1\tx,y\n"
        query.sink_csv(path, sep="|", overwrite=True)
        assert path.read_text() == "a|b\n1|x,y\n"
        query.write_csv(path, overwrite=True)
        assert path.read_text() == 'a,b\n1,"x,y"\n'
        assert query.sink_csv(tmp_path / "p.csv", profile=True) is not None
        with pytest.raises(ValueError, match="one character"):
            query.sink_csv(tmp_path / "e.csv", delim="||")
        with pytest.raises(ValueError, match="not both"):
            query.sink_csv(tmp_path / "e.csv", delim=",", sep=",")
        with pytest.raises(ValueError, match="delimiter"):
            query.sink_csv(tmp_path / "e.csv", delim='"')
        with pytest.raises(NotImplementedError, match="CSV cannot write column 'l'"):
            session.sql("SELECT [1, 2] AS l").sink_csv(tmp_path / "e.csv")
        assert sorted(p.name for p in tmp_path.iterdir()) == ["out.tsv", "p.csv"]


@pytest.mark.skipif(sys.platform == "win32", reason="Windows has no /dev/stdout")
def test_sink_csv_writes_to_standard_output(tmp_path):
    program = "import quixote as qe; qe.sql('SELECT range AS i FROM range(100000)').sink_csv('/dev/stdout')"
    done = subprocess.run([sys.executable, "-c", program], capture_output=True, check=True)
    assert done.stdout == ("i\n" + "".join(f"{i}\n" for i in range(100000))).encode()


def test_a_whole_file_sample_is_bounded_by_the_query_memory_limit(tmp_path):
    # Planning holds the sample outside of any query, so a file sampled whole may be at most a query's memory.
    path = tmp_path / "big.csv"
    path.write_text("a,b\n" + "1,x\n" * 400_000)
    with make_runtime() as runtime, qe.Session(runtime, query_memory_limit=512 << 10) as session:
        with pytest.raises(MemoryError, match="give sample_size a number of rows"):
            session.scan_csv(path, sample_size=-1)
        count = session.scan_csv(path, sample_size=1000).group_by([], [qe.count_rows().alias("n")])
        assert pa.table(count.collect(memory_limit=64 << 20)).to_pydict() == {"n": [400_000]}
    with make_runtime() as runtime, qe.Session(runtime) as session:
        query = session.scan_csv(path, sample_size=-1)
        assert list(query.schema.names) == ["a", "b"]


def test_scan_csv_on_the_default_session(tmp_path):
    path = tmp_path / "t.csv"
    path.write_text("x\n1\n2\n")
    assert table(qe.scan_csv(path).group_by([], [qe.count_rows().alias("n")])).to_pydict() == {"n": [2]}
