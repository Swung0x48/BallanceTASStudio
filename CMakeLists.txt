cmake_minimum_required(VERSION 3.24)
project(BallanceTASStudio VERSION 0.1.0 LANGUAGES C CXX)

# The engine (engine/) is not part of this build: it is built from the pinned BallanceMMO tree by
# engine/build/build_engine.py, with its own toolchain and architecture. This tree builds the core library,
# the CLI, the GUI (later) and the tests.

option(BTS_BUILD_TESTS "Build the offline tests" ON)
option(BTS_BUILD_GUI "Build the ImGui front end" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if (MSVC)
    add_compile_options(/utf-8 /permissive- /Zc:__cplusplus)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
endif ()

# Shipped binaries carry no path of the build machine: source paths in __FILE__ and the debug info are made relative to
# the source tree, and an executable names its .pdb by file name only. Set before the third-party targets so they get
# it too.
if (MSVC)
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" _bts_source_dir)
    add_compile_options(/d1trimfile:${_bts_source_dir})
    add_link_options(/PDBALTPATH:%_PDB%)
else ()
    # The build directory too: the debug info's compilation directory is the build directory. The last matching map
    # wins, so a build directory inside the source tree is mapped by its own entry.
    add_compile_options(-ffile-prefix-map=${CMAKE_SOURCE_DIR}=. -ffile-prefix-map=${CMAKE_BINARY_DIR}=.)
    # The programs find libbtstudio.so beside themselves ($ORIGIN), not in the absolute build directory.
    set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
endif ()

# Linux packages run on other distributions: libstdc++ and libgcc are linked in, so the binaries need only glibc
# (docs/packaging.md; the GCC Runtime Library Exception, THIRD_PARTY_NOTICES.md section 5).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    option(BTS_STATIC_LIBSTDCXX "Link libstdc++ and libgcc statically" ON)
    if (BTS_STATIC_LIBSTDCXX)
        add_link_options(-static-libstdc++ -static-libgcc)
    endif ()
endif ()

include(cmake/ThirdParty.cmake)

add_subdirectory(core)
add_subdirectory(cli)
if (BTS_BUILD_GUI)
    add_subdirectory(gui)
endif ()
if (BTS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif ()
