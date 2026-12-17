# btstudio-gui: the ImGui front end (docs/gui.md). SDL3 + OpenGL 3 core + Dear ImGui (docking) + ImPlot, all from
# submodules under third_party/. It reaches the core only through the C API (btstudio.h).

# SDL3, built static so the executable needs no SDL library beside it. The GUI uses no audio or camera.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_AUDIO OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
add_subdirectory(${BTS_THIRD_PARTY}/SDL ${CMAKE_BINARY_DIR}/third_party/SDL EXCLUDE_FROM_ALL)

# Dear ImGui (docking branch) with the SDL3 and OpenGL 3 backends, ImPlot, ImGuizmo's view cube (the Ball window) and
# imnodes (the Script debugger's graphs).
set(_imgui ${BTS_THIRD_PARTY}/imgui)
set(_implot ${BTS_THIRD_PARTY}/implot)
set(_imguizmo ${BTS_THIRD_PARTY}/ImGuizmo/src)
set(_imnodes ${BTS_THIRD_PARTY}/imnodes)
add_library(bts_imgui STATIC
        ${_imgui}/imgui.cpp ${_imgui}/imgui_draw.cpp ${_imgui}/imgui_tables.cpp ${_imgui}/imgui_widgets.cpp
        ${_imgui}/imgui_demo.cpp
        ${_imgui}/backends/imgui_impl_sdl3.cpp ${_imgui}/backends/imgui_impl_opengl3.cpp
        ${_implot}/implot.cpp ${_implot}/implot_items.cpp ${_implot}/implot_demo.cpp
        ${_imguizmo}/ImGuizmo.cpp
        ${_imnodes}/imnodes.cpp)
target_include_directories(bts_imgui PUBLIC ${_imgui} ${_imgui}/backends ${_implot} ${_imguizmo} ${_imnodes})
target_compile_definitions(bts_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(bts_imgui PUBLIC SDL3::SDL3-static)

add_executable(btstudio-gui
        main.cpp
        align.cpp
        app.cpp
        setup.cpp
        shell.cpp
        layouts.cpp
        guide.cpp
        sidebars.cpp
        ui.cpp
        reading.cpp
        gl.cpp
        windows/timeline.cpp
        windows/frame_inspector.cpp
        windows/game_view.cpp
        windows/view_camera.cpp
        windows/map.cpp
        windows/force_analysis.cpp
        windows/dashboard.cpp
        windows/compare.cpp
        windows/compare_views.cpp
        windows/records.cpp
        windows/settings.cpp
        windows/accuracy.cpp
        windows/log.cpp
        windows/engines.cpp
        windows/scripts.cpp)
target_include_directories(btstudio-gui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(btstudio-gui PRIVATE btstudio bts_imgui bts_miniz bts_yyjson)
set_target_properties(btstudio-gui PROPERTIES WIN32_EXECUTABLE ON MACOSX_BUNDLE OFF)
if (MSVC)
    set_target_properties(btstudio-gui PROPERTIES PDB_NAME btstudio_gui)
    target_link_options(btstudio-gui PRIVATE /INCREMENTAL:NO)
    target_compile_options(btstudio-gui PRIVATE /W4 /wd4100)
else ()
    target_compile_options(btstudio-gui PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif ()
