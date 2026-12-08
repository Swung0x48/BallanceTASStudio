# The fake engine speaks bts_proto.h with a cheap synthetic "physics", so the client and the scheduler can be tested
# without the game.
add_executable(bts_fake_engine fake_engine/main.cpp)
target_link_libraries(bts_fake_engine PRIVATE bts_proto)

add_executable(btstudio_tests
        main.cpp
        test_tas.cpp
        test_edit.cpp
        test_compare.cpp
        test_session.cpp
        test_view.cpp
        test_cli.cpp
        test_setup.cpp
        c_header.c)
target_link_libraries(btstudio_tests PRIVATE btstudio bts_doctest bts_miniz bts_yyjson)
target_compile_definitions(btstudio_tests PRIVATE BTS_FAKE_ENGINE="$<TARGET_FILE:bts_fake_engine>"
        BTS_CLI="$<TARGET_FILE:btstudio_cli>")
add_dependencies(btstudio_tests bts_fake_engine btstudio_cli)
# The core's tests, and the CLI's smoke tests (test_cli.cpp runs btstudio as a child process).
add_test(NAME btstudio_tests COMMAND btstudio_tests --test-suite-exclude=cli)
add_test(NAME btstudio_cli_tests COMMAND btstudio_tests --test-suite=cli)
