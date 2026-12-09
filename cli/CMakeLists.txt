# btstudio, the command line (docs/cli.md). The target is btstudio_cli because the core library is already btstudio;
# the executable is still named btstudio.
add_executable(btstudio_cli main.cpp commands.cpp)
target_link_libraries(btstudio_cli PRIVATE btstudio bts_yyjson bts_miniz)  # miniz: retail play's pictures
set_target_properties(btstudio_cli PROPERTIES OUTPUT_NAME btstudio)
if (MSVC)
    # btstudio.exe sits beside btstudio.dll: keep their .pdb and .ilk files apart.
    set_target_properties(btstudio_cli PROPERTIES PDB_NAME btstudio_cli)
    target_link_options(btstudio_cli PRIVATE /INCREMENTAL:NO)
    target_compile_options(btstudio_cli PRIVATE /W4)
else ()
    target_compile_options(btstudio_cli PRIVATE -Wall -Wextra)
endif ()
