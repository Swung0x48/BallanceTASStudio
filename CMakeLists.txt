cmake_minimum_required(VERSION 3.24)
# macOS: the programs run on macOS 13.3 and later (the first with floating-point std::to_chars), whatever the version of
# the machine that builds them. Set before project(); engine/build/build_engine.py gives the engine the same.
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "The oldest macOS the programs run on")
project(BallanceTASStudio VERSION 1.12.0 LANGUAGES C CXX)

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
    # The programs find libbtstudio.so / .dylib beside themselves ($ORIGIN, @loader_path), not in the absolute build
    # directory.
    if (APPLE)
        set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
        set(CMAKE_INSTALL_RPATH "@loader_path")
    else ()
        set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
    endif ()
endif ()

# Linux packages run on other distributions: libstdc++ and libgcc are linked in, so the binaries need only glibc
# (docs/packaging.md; the GCC Runtime Library Exception, THIRD_PARTY_NOTICES.md section 5).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    option(BTS_STATIC_LIBSTDCXX "Link libstdc++ and libgcc statically" ON)
    if (BTS_STATIC_LIBSTDCXX)
        add_link_options(-static-libstdc++ -static-libgcc)
    endif ()
endif ()

# The programs say which version they are (btstudio --version, the GUI's About).
add_compile_definitions(BTS_VERSION="${PROJECT_VERSION}")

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

# ---- Install: the folder to publish (docs/packaging.md) -------------------------------------------------------------
# `cmake --install <build> --prefix <dir>` fills <dir> with the package: the GUI, the CLI and the core library, the
# engines of BTS_ENGINE_DIR, the runtime libraries they need, the licences, the references and the skills, with
# MANIFEST.json, and checks it. scripts/package.py does the work, so the install and the script give the same folder
# and one list says what a package holds. <dir> must not exist or be empty; nothing is deleted.
set(BTS_ENGINE_DIR "" CACHE PATH
    "The built engines for the install: one folder per flavour, as engine/build/build_engine.py leaves them")
set(BTS_MOD_DIR "" CACHE PATH
    "Windows: the built mod for the original game, as mod/build/build_mod.py leaves it (empty: a package without it)")
option(BTS_INSTALL_ZIP "The install also writes the archive beside the prefix" OFF)
option(BTS_INSTALL_ALLOW_DIRTY "The install accepts a working tree with changes (not for a published package)" OFF)
find_package(Python3 COMPONENTS Interpreter)
set(_bts_package_args "")
if (BTS_INSTALL_ZIP)
    list(APPEND _bts_package_args --zip)
endif ()
if (BTS_INSTALL_ALLOW_DIRTY)
    list(APPEND _bts_package_args --allow-dirty)
endif ()
set(_bts_mod_args "")
if (NOT BTS_MOD_DIR STREQUAL "")
    set(_bts_mod_args "--mod \"${BTS_MOD_DIR}\"")
endif ()
# What cannot work is said at install time; the checks are made here, where if() knows ON and OFF.
if (NOT BTS_BUILD_GUI)
    install(CODE "message(FATAL_ERROR \"the install needs the GUI: configure with -DBTS_BUILD_GUI=ON\")")
elseif (BTS_ENGINE_DIR STREQUAL "")
    install(CODE "message(FATAL_ERROR \"the install needs the built engines: configure with -DBTS_ENGINE_DIR=<folder>\")")
elseif (NOT Python3_EXECUTABLE)
    install(CODE "message(FATAL_ERROR \"the install needs Python 3 (scripts/package.py)\")")
else ()
    install(CODE "
        execute_process(
            COMMAND \"${Python3_EXECUTABLE}\" -B \"${CMAKE_SOURCE_DIR}/scripts/package.py\"
                    --build \"${CMAKE_BINARY_DIR}\" --engines \"${BTS_ENGINE_DIR}\"
                    --prefix \"\${CMAKE_INSTALL_PREFIX}\" ${_bts_mod_args} ${_bts_package_args}
            RESULT_VARIABLE _bts_install_result)
        if (NOT _bts_install_result EQUAL 0)
            message(FATAL_ERROR \"the install did not pass (scripts/package.py, docs/packaging.md)\")
        endif ()
    ")
endif ()
