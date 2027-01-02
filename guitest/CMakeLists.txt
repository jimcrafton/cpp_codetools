# GUI tests: drive the real testharness .exe with SendInput and read its state over newui's automation
# pipe (3rdparty/newui/automation.md). Needs a desktop session nobody is using - SendInput moves the real
# cursor and the app must be in the foreground - so it is built apart from the unit tests and not run by
# them. Run it directly:  build\guitest\Debug\guitest_tests.exe
add_library(guitest_driver STATIC GuiDriver.cpp GuiDriver.h DisplayScale.cpp DisplayScale.h)
target_include_directories(guitest_driver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(guitest_driver PUBLIC psapi dwmapi)   # App::processUse, App::dragCornerBy

add_executable(guitest_tests guitest_tests.cpp)
target_link_libraries(guitest_tests PRIVATE guitest_driver GTest::gtest_main)
add_dependencies(guitest_tests testharness cppdebug_fixture)
target_compile_definitions(guitest_tests PRIVATE TESTHARNESS_EXE="$<TARGET_FILE:testharness>"
    # the debugger test launches this fixture from the testharness and sets breakpoints in its source
    DEBUG_FIXTURE_EXE="$<TARGET_FILE:cppdebug_fixture>"
    DEBUG_FIXTURE_SOURCE="${CMAKE_SOURCE_DIR}/unittests/fixtures/debug_target/target.cpp"
    # the code-size test configures and builds a small real project with the same CMake and generator
    CMAKE_EXE_PATH="${CMAKE_COMMAND}" CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}")

# Crashes and endless loops on purpose in bob's front end. No window and no input: run it like a unit test. Apart from
# them because every fault leaves a thread or a workspace behind.
add_executable(bob_fault_tests bob_fault_tests.cpp)
target_link_libraries(bob_fault_tests PRIVATE cppbuild GTest::gtest_main)
target_compile_definitions(bob_fault_tests PRIVATE BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}")

# The codetools IDE (ide/): same driver, its own exe so the testharness tests stay as they are.
add_executable(codetools_guitests codetools_tests.cpp codetools_mcp_tests.cpp codetools_debug_tests.cpp codetools_claude_tests.cpp codetools_workspace_tests.cpp codetools_run_tests.cpp
    codetools_options_tests.cpp codetools_classview_tests.cpp codetools_classdiagram_tests.cpp
    codetools_classedit_tests.cpp
    codetools_memberedit_tests.cpp
    codetools_projectedit_tests.cpp
    codetools_cl3d_tests.cpp
    codetools_cl4_tests.cpp
    codetools_bob_tests.cpp
    codetools_bobclasses_tests.cpp
    codetools_git_tests.cpp
    codetools_references_tests.cpp
    codetools_goto_tests.cpp
    codetools_performance_tests.cpp
    codetools_profile_tests.cpp
    codetools_toolbar_tests.cpp
    codetools_format_tests.cpp codetools_editing_tests.cpp
    codetools_newfile_tests.cpp
    codetools_newproject_tests.cpp
    codetools_addtarget_tests.cpp
    codetools_terminal_tests.cpp
    codetools_command_tests.cpp
    codetools_installer_tests.cpp
    codetools_hosts_tests.cpp
    codetools_scripting_tests.cpp
    codetools_theme_tests.cpp)
# unittests: wslssh.h, the host the remote tests connect to.
target_include_directories(codetools_guitests PRIVATE "${CMAKE_SOURCE_DIR}/unittests")
# mcp: the MCP tests talk to the IDE over its pipe as a client would. cppbuild: the profile tests ask Visual Studio's collector.
target_link_libraries(codetools_guitests PRIVATE guitest_driver GTest::gtest_main mcp cppbuild profile dwmapi bcrypt)
add_dependencies(codetools_guitests codetools cppdebug_fixture cppdebug_fixture_dll fake_sidecar)
target_compile_definitions(codetools_guitests PRIVATE CODETOOLS_EXE="$<TARGET_FILE:codetools>"
    # the class view test opens this repo itself
    CPPTOOLS_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    # the Claude tests run the IDE against the scripted sidecar: nothing reaches an account
    FAKE_SIDECAR_EXE="$<TARGET_FILE:fake_sidecar>"
    # the debugger tests launch the fixture (its "dll" mode loads the DLL) and set breakpoints in both sources
    DEBUG_FIXTURE_EXE="$<TARGET_FILE:cppdebug_fixture>"
    DEBUG_FIXTURE_SOURCE="${CMAKE_SOURCE_DIR}/unittests/fixtures/debug_target/target.cpp"
    DEBUG_FIXTURE_DLL_SOURCE="${CMAKE_SOURCE_DIR}/unittests/fixtures/debug_target/dll.cpp"
    # the bob test opens one of bob's own test programs (skipped without a checkout)
    BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}"
    # one whose bobc has -g for Linux (unittests/CMakeLists.txt)
    BOB_LINUX_TEST_ROOT="${CPPCODETOOLS_BOB_LINUX_ROOT}"
    # the installer tests make MSIs with it (skipped without a built one)
    WINSTALLER_TEST_ROOT="${CPPCODETOOLS_WINSTALLER_ROOT}")
