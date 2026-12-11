add_library(btstudio SHARED
        src/api.cpp
        src/common.cpp
        src/compare.cpp
        src/engine.cpp
        src/hash.cpp
        src/level.cpp
        src/pieces.cpp
        src/map.cpp
        src/project.cpp
        src/quirks.cpp
        src/retail.cpp
        src/retail_verify.cpp
        src/session.cpp
        src/snapstore.cpp
        src/settings.cpp
        src/setup.cpp
        src/tas.cpp
        src/trace.cpp
        src/view.cpp)
if (WIN32)
    target_sources(btstudio PRIVATE src/os_win.cpp)
    target_link_libraries(btstudio PRIVATE version)  # GetFileVersionInfo: the game copy's player and BML+ versions
else ()
    target_sources(btstudio PRIVATE src/os_posix.cpp)
endif ()
target_include_directories(btstudio PUBLIC include PRIVATE src)
target_compile_definitions(btstudio PRIVATE BTSTUDIO_BUILD)
target_link_libraries(btstudio PUBLIC bts_proto PRIVATE bts_miniz bts_yyjson bts_zstd)
set_target_properties(btstudio PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if (MSVC)
    target_compile_options(btstudio PRIVATE /W4 /wd4100)
else ()
    target_compile_options(btstudio PRIVATE -Wall -Wextra)
    find_package(Threads REQUIRED)
    target_link_libraries(btstudio PRIVATE Threads::Threads)
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(btstudio PRIVATE rt)
    endif ()
endif ()
