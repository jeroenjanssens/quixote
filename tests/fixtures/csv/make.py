"""Write the CSV files that tests/sql/csv reads, one quirk in each.

Run from the repository root after changing a file here:

    uv run --no-sync python tests/fixtures/csv/make.py

Each file is written byte for byte, so line endings, byte order marks and
invalid UTF-8 stay as they are meant. .gitattributes keeps Git from changing
them on checkout.
"""

import gzip as zlib_gzip
from pathlib import Path

HERE = Path(__file__).parent

# A small table with one column of each type that the reader infers.
HEADER = "id,name,score,day,flag"
ROWS = [
    "1,ada lovelace,12.5,2024-01-02,true",
    "2,alan turing,7,2023-12-31,false",
    "3,grace hopper,-0.25,2000-02-29,true",
]


def lines(rows, end="\n", final=True):
    text = end.join(rows)
    return text + end if final else text


FILES: dict[str, bytes] = {
    # The quirks of csv-cli-bench's messy check.
    "plain.csv": lines([HEADER, *ROWS]).encode(),
    "quoted_delimiter.csv": lines([HEADER, '1,"lovelace, ada",12.5,2024-01-02,true', *ROWS[1:]]).encode(),
    "embedded_newline.csv": lines([HEADER, '1,"ada\nlovelace",12.5,2024-01-02,true',
                                   '2,"alan\r\nturing",7,2023-12-31,false', ROWS[2]]).encode(),
    "escaped_quote.csv": lines([HEADER, '1,"ada ""the countess"" lovelace",12.5,2024-01-02,true', *ROWS[1:]]).encode(),
    "crlf.csv": lines([HEADER, *ROWS], end="\r\n").encode(),
    "utf8.csv": lines([HEADER, "1,ädä lovelace 日本 🦆,12.5,2024-01-02,true", *ROWS[1:]]).encode(),
    "bom.csv": b"\xef\xbb\xbf" + lines([HEADER, *ROWS]).encode(),
    "all_quoted.csv": lines(['"id","name","score","day","flag"',
                             *(",".join(f'"{v}"' for v in row.split(",")) for row in ROWS)]).encode(),
    "no_final_newline.csv": lines([HEADER, *ROWS], final=False).encode(),
    # Line endings.
    "lone_cr.csv": lines([HEADER, *ROWS], end="\r").encode(),
    "mixed_endings.csv": (HEADER + "\r\n" + ROWS[0] + "\n" + ROWS[1] + "\r" + ROWS[2] + "\r\n").encode(),
    "blank_lines.csv": lines([HEADER, "", ROWS[0], "", "", ROWS[1], ROWS[2], ""]).encode(),
    # Dialects.
    "semicolon.csv": lines([r.replace(",", ";") for r in [HEADER, *ROWS]]).encode(),
    "tab.tsv": lines([r.replace(",", "\t") for r in [HEADER, *ROWS]]).encode(),
    "pipe.csv": lines([r.replace(",", "|") for r in [HEADER, *ROWS]]).encode(),
    "sep_line.csv": lines(["sep=;", *(r.replace(",", ";") for r in [HEADER, *ROWS])]).encode(),
    # Fields quoted with |, which as a delimiter would split each row into more fields than the comma.
    "pipe_quoted.csv": lines(["|id|,|name|", "|1|,|a, b|", "|2|,|c|"]).encode(),
    "backslash_escape.csv": lines(["id,name", '1,"say \\"hi\\""', '2,"back\\\\slash"']).encode(),
    "comment.csv": lines(["# exported 2024-01-02", HEADER, ROWS[0], "# a note", *ROWS[1:]]).encode(),
    # NULLs and text.
    "empty_fields.csv": lines(["id,name,score", '1,,', '2,"",""', "3,x,1.5"]).encode(),
    "na_tokens.csv": lines(["id,score,word", "1,NA,NA", "2,N/A,N/A", "3,NULL,NULL", "4,null,null",
                            "5,None,None", "6,2.5,text"]).encode(),
    "spaces.csv": lines(["id,score,day,name", " 1 , 2.5 , 2024-01-02 , ada ", "2,3,2024-01-03,alan"]).encode(),
    "nul_bytes.csv": b"id,name\n1,a\x00b\n2,c\n",
    "invalid_utf8.csv": b"id,name\n1,ok\n2,caf\xe9\n",
    "utf16.csv": "id,name\n1,ada\n".encode("utf-16"),
    "utf16_no_bom.csv": "id,name\n1,ada\n2,alan\n".encode("utf-16-le"),
    # Ragged rows and quotes.
    "short_rows.csv": lines(["a,b,c", "1,2,3", "4,5", "6"]).encode(),
    "long_rows.csv": lines(["a,b", "1,2", "3,4,5", "6,7"]).encode(),
    "stray_quote.csv": lines(["id,text", '1,5" pipe', '2,"a"b', "3,plain"]).encode(),
    "inch_quote.csv": lines(["id,text", '1,5" pipe', "2,plain"]).encode(),
    "spaces_around_quotes.csv": lines(["id,name,n", '1, "x,y" ,2', '2,"b",3']).encode(),
    "one_column_blank.csv": lines(["x", "a", "", "b", ""]).encode(),
    "comment_cr.csv": b"id,name\n# a note\r1,a\n2,b\n",
    "unterminated.csv": lines(["id,text", "1,fine", '2,"never', "closed", "3,x"]).encode(),
    "header_names.csv": lines(["a,,a,b,a", "1,2,3,4,5"]).encode(),
    "header_only.csv": lines(["a,b"]).encode(),
    "empty.csv": b"",
    "trailing_delimiter.csv": lines(["a,b,", "1,2,", "3,4,"]).encode(),
    # Types.
    "types.csv": lines(["b,i,d,day,ts,tz,txt",
                        "TRUE,9223372036854775807,1e3,2024-02-29,2024-01-02 03:04:05,2024-01-02T03:04:05Z,007",
                        "false,-9223372036854775808,-inf,1970-01-01,2024-01-02T03:04:05.123456,2024-01-02 05:04:05+02:00,x",
                        "True,+5,.5,9999-12-31,2024-01-02 03:04,2024-01-02T03:04:05-01:30,"]).encode(),
    "big_integer.csv": lines(["n", "1", "9223372036854775808"]).encode(),
    "big_and_fraction.csv": lines(["n", "9007199254740993", "0.5"]).encode(),
    "times.csv": lines(["t,ns,day_or_time",
                        "03:04,2024-01-02 03:04:05.123456789,2024-01-02",
                        "23:59:59.5,2024-01-02 03:04:05.1,2024-01-02 03:04:05"]).encode(),
    "leading_zeros.csv": lines(["zip", "01234", "98765"]).encode(),
}


def gzip(data: bytes) -> bytes:
    """One gzip member, the same bytes on every run: no time and no name in its header."""
    return zlib_gzip.compress(data, compresslevel=9, mtime=0)


PLAIN = FILES["plain.csv"]
GZIP = gzip(PLAIN)
# The CRC is the first four of the eight bytes that end a member, its length the last four.
CORRUPT_CRC = GZIP[:-8] + bytes(b ^ 0xFF for b in GZIP[-8:-4]) + GZIP[-4:]
CORRUPT_LENGTH = GZIP[:-4] + bytes([GZIP[-4] ^ 1]) + GZIP[-3:]

# Gzip, read whatever the name: one member, two members split inside a row, zeros after the last member, bytes that are
# neither, and broken members.
FILES |= {
    "plain.csv.gz": GZIP,
    "members.csv.gz": gzip(PLAIN[:50]) + gzip(PLAIN[50:]),
    "zeros_after.csv.gz": GZIP + bytes(100),
    "junk_after.csv.gz": GZIP + b"junk",
    "zeros_then_junk.csv.gz": GZIP + bytes(10) + b"x",
    "bad_crc.csv.gz": CORRUPT_CRC,
    "bad_length.csv.gz": CORRUPT_LENGTH,
    "cut.csv.gz": GZIP[: len(GZIP) // 2],
    "gzip_without_name.data": GZIP,
    "twice.csv.gz": gzip(GZIP),
}


def main() -> None:
    for name, data in FILES.items():
        (HERE / name).write_bytes(data)


if __name__ == "__main__":
    main()
