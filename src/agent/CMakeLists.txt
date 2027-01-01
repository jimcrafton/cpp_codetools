# codetools_agent, for the host it is built on: Linux (static, so one program runs on every distribution) or macOS. Its own project: codetools
# itself is built on Windows, and runs this through WSL (the target `agent` of the root CMakeLists.txt, build.sh).
cmake_minimum_required(VERSION 3.22)
project(codetools_agent CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NEWUI "${ROOT}/3rdparty/newui" CACHE PATH "newui, for its json5 and googletest")
option(AGENT_TESTS "Build agent_tests" OFF)
find_package(Threads REQUIRED)

add_library(agent_core STATIC
    ${ROOT}/src/build/process_posix.cpp
    ${ROOT}/src/build/text.cpp
    ${ROOT}/src/mcp/json.cpp
    ${ROOT}/src/remote/link.cpp
    ${ROOT}/src/remote/sha256.cpp
    ${ROOT}/src/remote/work.cpp
    ask.cpp
    files.cpp
    folder.cpp
    gitwatch.cpp
    push.cpp
    jobs.cpp
    watch.cpp)
target_include_directories(agent_core PUBLIC ${ROOT}/include ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(agent_core SYSTEM PUBLIC ${NEWUI}/3rdparty/json5/include)
target_compile_options(agent_core PUBLIC -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(agent_core PUBLIC Threads::Threads)

add_executable(codetools_agent main.cpp)
target_link_libraries(codetools_agent PRIVATE agent_core)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(codetools_agent PRIVATE -static -s)
endif()

if(AGENT_TESTS)
    set(INSTALL_GTEST OFF)
    set(BUILD_GMOCK OFF)
    add_subdirectory(${NEWUI}/3rdparty/googletest googletest EXCLUDE_FROM_ALL)
    add_executable(agent_tests ${ROOT}/unittests/test_agent_posix.cpp ${ROOT}/unittests/test_agent_folder.cpp ${ROOT}/unittests/test_agent_watch.cpp ${ROOT}/unittests/test_agent_git.cpp ${ROOT}/unittests/test_remote_link.cpp)
    target_link_libraries(agent_tests PRIVATE agent_core GTest::gtest_main)
endif()
