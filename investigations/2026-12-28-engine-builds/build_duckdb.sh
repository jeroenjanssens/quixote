#!/usr/bin/env bash
# Build the Python package of a DuckDB that is not released, for the processors that we measure on.
#
#   build_duckdb.sh WORK_DIR [FLAGS]
#
# On Linux this is the build of DuckDB's own release wheels: cibuildwheel, the manylinux container, clang, ThinLTO and
# the same extensions. We change nothing but the processor: FLAGS is -O3 -march=x86-64-v3 (AVX2, BMI2 and FMA) unless you
# give others, or "" for none. It needs Docker, uv and about 10 GB in WORK_DIR and in memory.
#
# On macOS it runs the same CMake build with Xcode's clang, as cibuildwheel does there. Every Mac that DuckDB's arm64 wheels
# run on has the instructions that they use, so there are no FLAGS by default.
#
# The wheel ends up in WORK_DIR/wheelhouse. JOBS (default: 24) limits the processors.
set -euo pipefail

# The engine is that of the development wheel duckdb 2.1.0.dev2612211253, so the two differ only in who built them. With the
# engine of 24 December, the newest one on 27 December 2026, the newest client does not compile.
engine=168f583e3995fbc7421fb1c680ee2cfafb37ec4c
client=1ece4faa37ce2e92736929c8250fb3509d80934f
jobs=${JOBS:-24}

mkdir -p "$1" && cd "$1"
[ -d src ] || git clone -q --filter=blob:none https://github.com/duckdb/duckdb-python src
git -C src checkout -q "$client"
git -C src submodule update -q --init --filter=blob:none external/duckdb
git -C src/external/duckdb fetch -q --filter=blob:none --tags origin main
git -C src/external/duckdb checkout -q "$engine"

export CMAKE_BUILD_PARALLEL_LEVEL=$jobs
if [ "$(uname)" = Linux ]; then
  flags=${2--O3 -march=x86-64-v3}
  # The sources and objects stay in memory. The container sees nothing of this machine but the copied sources.
  export CIBW_CONTAINER_ENGINE="docker; disable_host_mount: True; create_args: --cpus=$jobs --tmpfs=/project:exec,size=40g"
  export CIBW_ENVIRONMENT="CC=clang CXX=clang++ CFLAGS=\"$flags\" CXXFLAGS=\"$flags\" CMAKE_BUILD_PARALLEL_LEVEL=$jobs"
  out=$PWD/wheelhouse; cd src  # The last step looks for the scripts of the project here.
  CIBW_BUILD="cp312-manylinux_$(uname -m)" CIBW_TEST_SKIP='*' uvx cibuildwheel==4.3.1 --platform linux --output-dir "$out" .
else
  flags=${2-}
  export CFLAGS=$flags CXXFLAGS=$flags MACOSX_DEPLOYMENT_TARGET=11.0 SKBUILD_CMAKE_DEFINE=DUCKDB_PY_LTO=thin
  uv build --wheel --python 3.12 --out-dir wheelhouse src
fi
ls -l "$(dirname "$PWD")/wheelhouse" 2> /dev/null || ls -l wheelhouse
