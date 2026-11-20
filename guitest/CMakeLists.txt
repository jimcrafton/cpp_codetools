# GUI tests: drive the real testharness .exe with SendInput and read its state over newui's automation
# pipe (3rdparty/newui/automation.md). Needs a desktop session nobody is using - SendInput moves the real
# cursor and the app must be in the foreground - so it is built apart from the unit tests and not run by
# them. Run it directly:  build\guitest\Debug\guitest_tests.exe
add_library(guitest_driver STATIC GuiDriver.cpp GuiDriver.h DisplayScale.cpp DisplayScale.h)
target_include_directories(guitest_driver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(guitest_tests guitest_tests.cpp)
target_link_libraries(guitest_tests PRIVATE guitest_driver GTest::gtest_main)
add_dependencies(guitest_tests testharness)
target_compile_definitions(guitest_tests PRIVATE TESTHARNESS_EXE="$<TARGET_FILE:testharness>"
    # the code-size test configures and builds a small real project with the same CMake and generator
    CMAKE_EXE_PATH="${CMAKE_COMMAND}" CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}")
