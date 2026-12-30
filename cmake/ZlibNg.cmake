# Private, pinned inflater for gzip input. No package discovery or build-time downloads.
# Mirrors what zlib-ng's own CMake build does with ZLIB_COMPAT=OFF, WITH_GZFILEOP=OFF and
# WITH_RUNTIME_CPU_DETECTION=OFF: the functions are chosen when compiling, from the target's baseline instructions.
set(quixote_zlib_ng_root "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-ng")
set(quixote_zlib_ng_names "${CMAKE_CURRENT_SOURCE_DIR}/src/csv/zlib_ng_names.h")
set(quixote_zlib_ng_include "${CMAKE_CURRENT_BINARY_DIR}/zlib-ng")
# The generated public headers, as upstream configures them for a build without a symbol prefix: the names header
# below renames every external symbol instead.
configure_file("${quixote_zlib_ng_root}/zlib-ng.h.in" "${quixote_zlib_ng_include}/zlib-ng.h" @ONLY)
configure_file("${quixote_zlib_ng_root}/zconf-ng.h.in" "${quixote_zlib_ng_include}/zconf-ng.h" @ONLY)
configure_file("${quixote_zlib_ng_root}/zlib_name_mangling.h.empty"
  "${quixote_zlib_ng_include}/zlib_name_mangling-ng.h" COPYONLY)
set(quixote_zlib_ng_sources
  adler32.c compress.c crc32.c crc32_braid_comb.c deflate.c deflate_fast.c deflate_huff.c deflate_medium.c
  deflate_quick.c deflate_rle.c deflate_slow.c deflate_stored.c functable.c infback.c inflate.c inftrees.c
  insert_string.c insert_string_roll.c trees.c uncompr.c zutil.c
  arch/generic/adler32_c.c arch/generic/adler32_fold_c.c arch/generic/chunkset_c.c arch/generic/compare256_c.c
  arch/generic/crc32_braid_c.c arch/generic/crc32_chorba_c.c arch/generic/crc32_fold_c.c arch/generic/slide_hash_c.c)
list(TRANSFORM quixote_zlib_ng_sources PREPEND "${quixote_zlib_ng_root}/")
set(quixote_zlib_ng_definitions WITH_ALL_FALLBACKS DISABLE_RUNTIME_CPU_DETECTION)
# Every AArch64 processor has NEON, and every Apple one CRC32 too: the compiler targets them by default there.
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$" AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  list(APPEND quixote_zlib_ng_sources
    "${quixote_zlib_ng_root}/arch/arm/adler32_neon.c" "${quixote_zlib_ng_root}/arch/arm/chunkset_neon.c"
    "${quixote_zlib_ng_root}/arch/arm/compare256_neon.c" "${quixote_zlib_ng_root}/arch/arm/slide_hash_neon.c"
    "${quixote_zlib_ng_root}/arch/arm/crc32_armv8.c")
  list(APPEND quixote_zlib_ng_definitions ARM_FEATURES ARM_NEON ARM_NEON_HASLD4 ARM_CRC32 ARM_CRC32_INTRIN
    HAVE_ARM_ACLE_H)
endif()
add_library(quixote_zlib_ng STATIC ${quixote_zlib_ng_sources})
add_library(Quixote::zlib_ng_private ALIAS quixote_zlib_ng)
set_target_properties(quixote_zlib_ng PROPERTIES
  EXPORT_NAME zlib_ng_private C_VISIBILITY_PRESET hidden C_STANDARD 11)
target_include_directories(quixote_zlib_ng PRIVATE "${quixote_zlib_ng_root}")
target_include_directories(quixote_zlib_ng PUBLIC "$<BUILD_INTERFACE:${quixote_zlib_ng_include}>")
target_compile_definitions(quixote_zlib_ng PRIVATE ${quixote_zlib_ng_definitions})
if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  target_compile_definitions(quixote_zlib_ng PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
  target_compile_options(quixote_zlib_ng PRIVATE "/FI${quixote_zlib_ng_names}")
else()
  target_compile_definitions(quixote_zlib_ng PRIVATE HAVE_VISIBILITY_HIDDEN
    HAVE_ATTRIBUTE_ALIGNED HAVE_BUILTIN_ASSUME_ALIGNED HAVE_BUILTIN_CTZ HAVE_BUILTIN_CTZLL)
  # Hidden symbols still take part in a static link. Renaming them keeps this inflater apart from any zlib-ng library
  # that the application links.
  target_compile_options(quixote_zlib_ng PRIVATE -include "${quixote_zlib_ng_names}")
endif()
