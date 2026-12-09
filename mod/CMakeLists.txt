# BTStudioIO, the Studio's BML+ mod for retail playback (docs/retail.md, docs/retail-design.md 3).
#
# A standalone 32-bit project: the root CMakeLists.txt does not add it, so the ordinary build never needs BML+ or the
# Virtools SDK. Build it with mod/build/build_mod.py, which passes the SDK locations, the path trims and the build id.
cmake_minimum_required(VERSION 3.24)
project(BTStudioIO LANGUAGES C CXX)

if (NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "BTStudioIO is a mod for the 32-bit game: configure with an x86 toolchain (build_mod.py)")
endif ()

set(BTS_MOD_BUILD_ID "btsio-dev" CACHE STRING "build id (build_mod.py sets it)")

# 0.3.14's BMLConfig puts its own FindVirtoolsSDK.cmake on the module path (VIRTOOLS_SDK_PATH); 0.3.12's calls a bare
# find_dependency(VirtoolsSDK) and needs VirtoolsSDK_DIR. build_mod.py passes both.
find_package(BML CONFIG REQUIRED)

# The SDK version, for the HELLO build string.
file(STRINGS "${BML_DIR}/../../../include/BML/Version.h" _bml_version_line REGEX "#define BML_VERSION \"")
string(REGEX MATCH "\"([0-9.]+)\"" _m "${_bml_version_line}")
set(BTS_BML_SDK_VERSION "${CMAKE_MATCH_1}")
if (NOT BTS_BML_SDK_VERSION)
    message(FATAL_ERROR "cannot read BML_VERSION from the SDK's Version.h")
endif ()
message(STATUS "BML+ SDK ${BTS_BML_SDK_VERSION}, build id ${BTS_MOD_BUILD_ID}")

set(BTS_MOD_SOURCES
        src/shell.hpp
        src/shell_imod.cpp
        src/channel.hpp
        src/channel.cpp
        src/shm_layout.hpp
        src/vhook.hpp
        src/vhook.cpp
        src/player.hpp
        src/player.cpp
        src/events.hpp
        src/events.cpp
        src/record.hpp
        src/record_basic.cpp
        src/record_ivp.cpp
        src/hs.cpp
        src/ivp2002_read.hpp
        src/ivp2002_read.cpp
        src/phys_patch.cpp
        src/focus.cpp
        src/picture.hpp
        src/capture.hpp
        src/capture.cpp
        src/fpu.cpp
        src/version.hpp
)

if (COMMAND bml_add_mod)
    # 0.3.14: the SDK's BMLMod.cmake exports BMLEntry / BMLExit, sets the .bmodp suffix and pins the loader's runtime.
    bml_add_mod(BTStudioIO ${BTS_MOD_SOURCES})
else ()
    # 0.3.12 has no BMLMod.cmake: BallrainIO's form (Ballrain BallrainIO/CMakeLists.txt).
    add_library(BTStudioIO SHARED ${BTS_MOD_SOURCES})
    target_link_libraries(BTStudioIO PRIVATE BML)
    target_compile_features(BTStudioIO PRIVATE cxx_std_20)
    target_link_options(BTStudioIO PRIVATE "/EXPORT:BMLEntry" "/EXPORT:BMLExit")
    set_target_properties(BTStudioIO PROPERTIES PREFIX "" SUFFIX ".bmodp" MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif ()

target_include_directories(BTStudioIO PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../proto"
        "${CMAKE_CURRENT_SOURCE_DIR}/../engine/host/x86p2002")   # ivp2002.h only, included in place
target_compile_definitions(BTStudioIO PRIVATE
        BTS_MOD_BUILD_ID="${BTS_MOD_BUILD_ID}"
        BTS_BML_SDK_VERSION="${BTS_BML_SDK_VERSION}"
        NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(BTStudioIO PRIVATE /W3 /EHsc)
target_link_libraries(BTStudioIO PRIVATE bcrypt user32)

# The hidden start's focus guard (docs/retail-design.md 6, "Focus"): BTStudioIO_start.exe makes a suspended game load
# BTStudioIO_nofocus.dll on its main thread before the game's code runs. Both are x86 like the game, need neither
# BML+ nor Virtools, and link the C runtime statically so they import only system DLLs. The Studio finds them beside
# the mod file it resolves; they are not installed into the game copy.
add_library(BTStudioIO_nofocus SHARED nofocus/nofocus.c)
add_executable(BTStudioIO_start nofocus/start.c)
foreach (t BTStudioIO_nofocus BTStudioIO_start)
    set_target_properties(${t} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_compile_definitions(${t} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    target_compile_options(${t} PRIVATE /W3)
endforeach ()
target_link_libraries(BTStudioIO_nofocus PRIVATE user32)
