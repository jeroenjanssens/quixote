# Private zlib-ng inflater

Unmodified library sources from zlib-ng 2.3.3, built by `cmake/ZlibNg.cmake`
and linked into the CSV reader, which inflates gzip input with them.
`third_party/provenance.json` records the tag, commit, source archive hash and
per-file SHA-256 hashes. The zlib license, upstream's `LICENSE.md`, is kept as
`LICENSE` and is also included in installed packages.

Only the library's own sources, the generic functions and the AArch64 ones
are included. The gzip file functions, the CPU detection at run time, the
other architectures, the tests, the tools and upstream's CMake build are
omitted: the build chooses the functions when it compiles, as upstream does with
`WITH_RUNTIME_CPU_DETECTION=OFF`. Apple's AArch64 processors all have NEON and
CRC32. Other targets use the generic functions until their own are measured.

`src/csv/zlib_ng_names.h` renames every external symbol with a `quixote_`
prefix, and the build hides them. An application can therefore link its own
zlib or zlib-ng. After an update, compare the header with the archive's
symbols. This prints any name that still needs a line there:

```sh
nm -g --defined-only build/dev/libquixote_zlib_ng.a | awk 'NF == 3 && $3 !~ /^_?quixote_/'
```
