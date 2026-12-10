# Third-party code, all from submodules under third_party/ (git submodule update --init). BallanceMMO is not
# built here; engine/build/build_engine.py uses it.

if (NOT DEFINED BTS_THIRD_PARTY)
    set(BTS_THIRD_PARTY ${CMAKE_CURRENT_LIST_DIR}/../third_party)
endif ()

# miniz: zlib-compatible streams for legacy .tas files, and PNG output.
# The amalgamation is built by hand so that miniz's own CMake (install rules, examples) stays out.
if (NOT TARGET bts_miniz)
    set(_mz ${BTS_THIRD_PARTY}/miniz)
    add_library(bts_miniz STATIC
            ${_mz}/miniz.c ${_mz}/miniz_tdef.c ${_mz}/miniz_tinfl.c ${_mz}/miniz_zip.c)
    target_include_directories(bts_miniz PUBLIC ${_mz} ${CMAKE_CURRENT_BINARY_DIR}/miniz_export)
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/miniz_export/miniz_export.h "#pragma once\n#define MINIZ_EXPORT\n")
    target_compile_definitions(bts_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
endif ()

# zstd: the pack a record's snapshot files become while it is closed (core/src/snapstore.cpp). The library's C files
# without its assembly, its threads and its own CMake.
if (NOT TARGET bts_zstd)
    set(_zstd ${BTS_THIRD_PARTY}/zstd/lib)
    file(GLOB _zstd_sources ${_zstd}/common/*.c ${_zstd}/compress/*.c ${_zstd}/decompress/*.c)
    add_library(bts_zstd STATIC ${_zstd_sources})
    target_include_directories(bts_zstd PUBLIC ${_zstd})
    target_compile_definitions(bts_zstd PRIVATE ZSTD_DISABLE_ASM)
    set_target_properties(bts_zstd PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif ()

# yyjson: project files and JSON output.
if (NOT TARGET bts_yyjson)
    add_library(bts_yyjson STATIC ${BTS_THIRD_PARTY}/yyjson/src/yyjson.c)
    target_include_directories(bts_yyjson PUBLIC ${BTS_THIRD_PARTY}/yyjson/src)
endif ()

# doctest: header-only tests.
if (NOT TARGET bts_doctest)
    add_library(bts_doctest INTERFACE)
    target_include_directories(bts_doctest INTERFACE ${BTS_THIRD_PARTY}/doctest/doctest)
endif ()

# The wire and shared-memory contract between the core and the engines.
if (NOT TARGET bts_proto)
    add_library(bts_proto INTERFACE)
    target_include_directories(bts_proto INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../proto)
endif ()
