#!/usr/bin/env bash
#
# mayhem/build.sh — build the libcudf host-side parser harnesses (no nvcc, no GPU).
#
# libcudf is a CUDA library; its full CMake build needs nvcc and fetches ~15 dependencies. The
# code that parses untrusted input on the host (Parquet thrift footer reader/writer, the regex
# compiler, the Avro container header, the Parquet page index/page header/bloom filter header, the ORC protobuf tail) is plain C++ in .cpp files, so this script compiles exactly those upstream sources
# with clang, instrumented with $SANITIZER_FLAGS + SanCov, against the CUDA 12.4 headers and the
# pinned RAPIDS header libraries cached under /opt/toolchains/deps (see mayhem/Dockerfile).
# Re-runnable and offline: everything is recompiled into mayhem/build/ (gitignored).
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${SRC:=/mayhem}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

DEPS=/opt/toolchains/deps
B="$SRC/mayhem/build"
mkdir -p "$B/gen/cudf" "$B/fuzz" "$B/test" "$B/bin"

# cudf's CMake generates include/cudf/logger_macros.hpp from rapids-logger's template
# (create_logger_macros(CUDF "cudf::default_logger()" include/cudf)); do the same substitution.
sed -e 's/@_RAPIDS_LOGGER_MACRO_PREFIX@/CUDF/g' \
    -e 's/@_RAPIDS_LOGGER_DEFAULT_LOGGER@/cudf::default_logger()/g' \
    "$DEPS/rapids-logger-0.3.0/src/cmake/logger_macros.hpp.in" > "$B/gen/cudf/logger_macros.hpp.tmp"
mv "$B/gen/cudf/logger_macros.hpp.tmp" "$B/gen/cudf/logger_macros.hpp"
# rmm generates rmm/logger_macros.hpp the same way; only the gtests' headers include it.
mkdir -p "$B/gen/rmm"
sed -e 's/@_RAPIDS_LOGGER_MACRO_PREFIX@/RMM/g' \
    -e 's/@_RAPIDS_LOGGER_DEFAULT_LOGGER@/rmm::default_logger()/g' \
    "$DEPS/rapids-logger-0.3.0/src/cmake/logger_macros.hpp.in" > "$B/gen/rmm/logger_macros.hpp.tmp"
mv "$B/gen/rmm/logger_macros.hpp.tmp" "$B/gen/rmm/logger_macros.hpp"

INC=(-I"$SRC/cpp/include" -I"$SRC/cpp/src" -I"$B/gen"
     -I"$DEPS/cccl-3.7.0/src/libcudacxx/include" -I"$DEPS/cccl-3.7.0/src/thrust" -I"$DEPS/cccl-3.7.0/src/cub"
     -I"$DEPS/rmm-27.02/src/cpp/include" -I"$DEPS/rmm-27.02/include"
     -I"$DEPS/nvtx-3.2.0/src/c/include" -I"$DEPS/thread-pool-4.1.0/src/include"
     -I"$DEPS/rapids-logger-0.3.0/src/include"
     -isystem "$DEPS/cuda-headers-12.4/include")
# Host-only build of the CUDA headers: thrust's device system is the C++ backend; logging is
# compiled out (the logger implementation lives in libcudf's spdlog-backed rapids-logger lib).
DEFS=(-DTHRUST_DEVICE_SYSTEM=THRUST_DEVICE_SYSTEM_CPP -DCUDF_LOG_ACTIVE_LEVEL=RAPIDS_LOGGER_LOG_LEVEL_OFF)
CUDART=/usr/lib/x86_64-linux-gnu/libcudart.so.12

# Upstream sources per target.
PQ_SRCS=(src/io/parquet/compact_protocol_reader.cpp src/io/parquet/compact_protocol_writer.cpp
         src/io/parquet/experimental/parquet_footer.cpp src/utilities/host_worker_pool.cpp)
RX_SRCS=(src/strings/regex/regcomp.cpp src/strings/regex/glushkov_regcomp.cpp
         src/strings/regex/regex_program.cpp)
AV_SRCS=(src/io/avro/avro.cpp)
# Page index / page header / bloom filter header: the thrift reader plus hybrid_scan.cpp for the
# public dictionary_page_length (its hybrid_scan_reader methods are dropped by --gc-sections).
PI_SRCS=("${PQ_SRCS[@]}" src/io/parquet/experimental/hybrid_scan.cpp)
OR_SRCS=(src/io/orc/orc.cpp)
RS_SRCS=(src/io/utilities/row_selection.cpp)
ALL_SRCS=("${PQ_SRCS[@]}" "${RX_SRCS[@]}" "${AV_SRCS[@]}" src/io/parquet/experimental/hybrid_scan.cpp
          "${OR_SRCS[@]}" "${RS_SRCS[@]}")

# compile <outdir> <flags...> -- <srcs...>
compile() {
  local out=$1; shift
  local flags=()
  while [ "$1" != "--" ]; do flags+=("$1"); shift; done; shift
  printf '%s\n' "$@" | xargs -P "$MAYHEM_JOBS" -I{} sh -c '
    s=$1; shift; o="$OUT/$(echo "$s" | tr / _).o"
    exec "$CXX" "$@" -c "$SRC/cpp/$s" -o "$o"' _ {} "${flags[@]}"
}
obj() { echo "$1/$(echo "$2" | tr / _).o"; }

# 1) Sanitized + SanCov-instrumented upstream objects (the fuzzed code), DWARF 3.
# shellcheck disable=SC2086
FUZZ_FLAGS=(-std=c++20 -O1 -ffunction-sections -fdata-sections $SANITIZER_FLAGS -fsanitize=fuzzer-no-link $DEBUG_FLAGS "${DEFS[@]}" "${INC[@]}")
export OUT="$B/fuzz" SRC CXX
compile "$B/fuzz" "${FUZZ_FLAGS[@]}" -- "${PQ_SRCS[@]}" "${RX_SRCS[@]}" "${AV_SRCS[@]}" \
  src/io/parquet/experimental/hybrid_scan.cpp "${OR_SRCS[@]}"

# shellcheck disable=SC2086
$CXX "${FUZZ_FLAGS[@]}" -c "$SRC/mayhem/lsan_off.cc" -o "$B/fuzz/lsan_off.o"
# shellcheck disable=SC2086
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o "$B/fuzz/standalone_main.o"

link_target() {
  local name=$1; shift
  local objs=()
  for s in "$@"; do objs+=("$(obj "$B/fuzz" "$s")"); done
  # shellcheck disable=SC2086
  $CXX "${FUZZ_FLAGS[@]}" -c "$SRC/mayhem/harnesses/$name.cpp" -o "$B/fuzz/$name.o"
  # lld + --gc-sections drops regex_program::compute_working_memory_size, whose callee is
  # GPU-side (regexec.cpp) and never reached from these harnesses. -fdata-sections lets it also drop
  # the UBSan type descriptors of hybrid_scan.cpp's hybrid_scan_reader methods (typeinfo for
  # column_view / datasource / ast::*, defined only in the nvcc-built libcudf).
  # shellcheck disable=SC2086
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE -fuse-ld=lld -Wl,--gc-sections \
    "$B/fuzz/$name.o" "${objs[@]}" "$B/fuzz/lsan_off.o" "$CUDART" -lpthread -o "$B/bin/$name"
  # shellcheck disable=SC2086
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS -fuse-ld=lld -Wl,--gc-sections \
    "$B/fuzz/standalone_main.o" "$B/fuzz/$name.o" "${objs[@]}" "$B/fuzz/lsan_off.o" "$CUDART" -lpthread \
    -o "$B/bin/$name-standalone"
}
link_target fuzz_parquet_footer "${PQ_SRCS[@]}"
link_target fuzz_regex_compile "${RX_SRCS[@]}"
link_target fuzz_avro_container "${AV_SRCS[@]}"
link_target fuzz_parquet_page_index "${PI_SRCS[@]}"
link_target fuzz_orc_tail "${OR_SRCS[@]}"

# 2) Known-answer self test, normal flags (no sanitizers), same upstream sources.
# shellcheck disable=SC2206
TEST_FLAGS=(-std=c++20 -O1 -ffunction-sections -fdata-sections $COVERAGE_FLAGS "${DEFS[@]}" "${INC[@]}")
export OUT="$B/test"
compile "$B/test" "${TEST_FLAGS[@]}" -- "${ALL_SRCS[@]}"
tobjs=()
for s in "${ALL_SRCS[@]}"; do tobjs+=("$(obj "$B/test" "$s")"); done
$CXX "${TEST_FLAGS[@]}" -fuse-ld=lld -Wl,--gc-sections "$SRC/mayhem/selftest/cudf_selftest.cpp" \
  "${tobjs[@]}" "$CUDART" -lpthread -o "$B/bin/cudf_selftest"

# 3) Upstream's host-only gtests, unmodified, with the normal flags:
#    cpp/tests/io/compact_protocol_reader_test.cpp, cpp/tests/io/experimental/parquet_footer_facade_test.cpp
#    and cpp/tests/io/row_selection_test.cpp (CMakeLists.txt ConfigureTest
#    COMPACT_PROTOCOL_READER_TEST / PARQUET_FOOTER_FACADE_TEST / ROW_SELECTION_TEST). mayhem/gtest/include shadows three
#    cudf_test headers whose real versions need the GPU test library (see the headers); everything
#    else is upstream's. GoogleTest is the pinned static build in the image.
GTEST="$DEPS/googletest-1.17.0"
# shellcheck disable=SC2206
GT_FLAGS=(-std=c++20 -O1 -ffunction-sections -fdata-sections $COVERAGE_FLAGS "${DEFS[@]}" -I"$SRC/mayhem/gtest/include" "${INC[@]}"
          -I"$SRC/cpp" -isystem "$GTEST/include")
for t in compact_protocol_reader_test:io/compact_protocol_reader_test.cpp \
         parquet_footer_facade_test:io/experimental/parquet_footer_facade_test.cpp; do
  name=${t%%:*}; src=${t#*:}
  $CXX "${GT_FLAGS[@]}" -c "$SRC/cpp/tests/$src" -o "$B/test/$name.o"
  $CXX "${GT_FLAGS[@]}" -fuse-ld=lld -Wl,--gc-sections "$B/test/$name.o" \
    "$(obj "$B/test" src/io/parquet/compact_protocol_reader.cpp)" \
    "$(obj "$B/test" src/io/parquet/compact_protocol_writer.cpp)" \
    "$(obj "$B/test" src/io/parquet/experimental/parquet_footer.cpp)" \
    "$(obj "$B/test" src/utilities/host_worker_pool.cpp)" \
    "$GTEST/lib/libgtest.a" "$CUDART" -lpthread -o "$B/bin/$name"
done
$CXX "${GT_FLAGS[@]}" -c "$SRC/cpp/tests/io/row_selection_test.cpp" -o "$B/test/row_selection_test.o"
$CXX "${GT_FLAGS[@]}" -fuse-ld=lld -Wl,--gc-sections "$B/test/row_selection_test.o" \
  "$(obj "$B/test" src/io/utilities/row_selection.cpp)" "$GTEST/lib/libgtest.a" "$CUDART" -lpthread \
  -o "$B/bin/row_selection_test"

ls -l "$B/bin"
