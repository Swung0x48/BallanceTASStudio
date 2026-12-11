# The fake engine speaks bts_proto.h with a cheap synthetic "physics", so the client and the scheduler can be tested
# without the game.
add_executable(bts_fake_engine fake_engine/main.cpp)
target_link_libraries(bts_fake_engine PRIVATE bts_proto)
# The same source as the retail game's stand-in (test_retail.cpp copies it to <copy>/Bin/Player.exe): Windows only.
if (WIN32)
    add_executable(bts_fake_player fake_engine/main.cpp fake_engine/fake_player.rc)
    target_compile_definitions(bts_fake_player PRIVATE BTS_FAKE_PLAYER)
    target_link_libraries(bts_fake_player PRIVATE bts_proto)
endif ()

add_executable(btstudio_tests
        main.cpp
        test_tas.cpp
        test_edit.cpp
        test_compare.cpp
        test_forces.cpp
        test_hs.cpp
        test_session.cpp
        test_snapshot.cpp
        test_view.cpp
        test_cli.cpp
        test_setup.cpp
        test_retail.cpp
        test_retail_verify.cpp
        test_game_trace.cpp
        test_align.cpp
        ${CMAKE_SOURCE_DIR}/gui/align.cpp
        c_header.c)
target_include_directories(btstudio_tests PRIVATE ${CMAKE_SOURCE_DIR}/gui)
target_link_libraries(btstudio_tests PRIVATE btstudio bts_doctest bts_miniz bts_yyjson)
target_compile_definitions(btstudio_tests PRIVATE BTS_FAKE_ENGINE="$<TARGET_FILE:bts_fake_engine>"
        BTS_CLI="$<TARGET_FILE:btstudio_cli>")
add_dependencies(btstudio_tests bts_fake_engine btstudio_cli)
if (WIN32)
    target_compile_definitions(btstudio_tests PRIVATE BTS_FAKE_PLAYER="$<TARGET_FILE:bts_fake_player>")
    add_dependencies(btstudio_tests bts_fake_player)
endif ()
# The core's tests, and the CLI's smoke tests (test_cli.cpp runs btstudio as a child process).
add_test(NAME btstudio_tests COMMAND btstudio_tests --test-suite-exclude=cli)
add_test(NAME btstudio_cli_tests COMMAND btstudio_tests --test-suite=cli)
# Every reason the engine gives for a refused restore has an entry in the GUI's reason table (gui/app.cpp).
find_package(Python3 COMPONENTS Interpreter)
if (Python3_Interpreter_FOUND)
    add_test(NAME restore_reasons COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_restore_reasons.py
            ${PROJECT_SOURCE_DIR})
endif ()
