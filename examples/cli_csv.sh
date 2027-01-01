#!/bin/sh
# Query CSV with the quixote program: from a file, from a pipe, and into a new file.
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

printf 'city,visits\nLisbon,12\nPorto,NA\nBraga,7\nLisbon,3\n' > visits.csv

# The rows of a query go to stdout as CSV with a header.
quixote -c "SELECT city, sum(visits) AS visits FROM 'visits.csv' GROUP BY city ORDER BY city"

# Read stdin, gzip or not, through /dev/stdin.
gzip -c visits.csv | quixote -c "SELECT count(*) AS n FROM '/dev/stdin'"

# Several statements run in order; COPY writes a file.
quixote -c "
  CREATE VIEW busy AS SELECT * FROM 'visits.csv' WHERE visits > 5;
  COPY busy TO 'busy.tsv';
  SELECT * FROM 'busy.tsv';
"

# A reader that stops early ends the query; the exit status stays 0.
quixote -c "SELECT * FROM range(1000000000)" | head -n 3
