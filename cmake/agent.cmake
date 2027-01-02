# codetools_agent, the program for remote hosts (src/agent), into <bin>/agents: for Linux with the C++ compiler and CMake of a WSL distribution, for
# an arm64 Mac with zig. Without them the IDE is built without that program, and says so when a host needs it. One for another CPU is built there with
# src/agent/build.sh and put into the same folder.
set(CPPCODETOOLS_AGENT_WSL "" CACHE STRING "The WSL distribution that builds codetools_agent; empty: the default one")
option(CPPCODETOOLS_AGENT "Build codetools_agent for Linux hosts, through WSL" ON)
set(CODETOOLS_AGENT_DIR "${CMAKE_BINARY_DIR}/agents")
file(MAKE_DIRECTORY "${CODETOOLS_AGENT_DIR}")
set(CODETOOLS_AGENT_PROGRAMS "")   # what this build makes

include(${CMAKE_CURRENT_SOURCE_DIR}/src/agent/sources.cmake)
list(TRANSFORM AGENT_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
list(TRANSFORM AGENT_TEST_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
file(GLOB agent_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/agent/* ${CMAKE_CURRENT_SOURCE_DIR}/include/remote/*.h)
set(agent_depends ${agent_files} ${AGENT_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src/build/lines.h ${CMAKE_CURRENT_SOURCE_DIR}/include/build/process.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/mcp/json.h)

if(CPPCODETOOLS_AGENT AND NOT DEFINED CACHE{CODETOOLS_AGENT_CPU})
    set(wsl_command wsl.exe)
    if(CPPCODETOOLS_AGENT_WSL)
        list(APPEND wsl_command -d "${CPPCODETOOLS_AGENT_WSL}")
    endif()
    execute_process(COMMAND ${wsl_command} --exec sh -c "command -v cmake >/dev/null && command -v c++ >/dev/null && uname -m"
        OUTPUT_VARIABLE agent_cpu RESULT_VARIABLE agent_result ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 30)
    if(agent_result EQUAL 0 AND agent_cpu MATCHES "^[a-z0-9_]+$")
        set(CODETOOLS_AGENT_CPU "${agent_cpu}" CACHE INTERNAL "CPU of the WSL that builds codetools_agent")
    else()
        message(STATUS "codetools_agent is not built: no WSL with cmake and c++")
    endif()
endif()

if(CPPCODETOOLS_AGENT AND CODETOOLS_AGENT_CPU)
    set(wsl_command wsl.exe)
    if(CPPCODETOOLS_AGENT_WSL)
        list(APPEND wsl_command -d "${CPPCODETOOLS_AGENT_WSL}")
    endif()
    set(CODETOOLS_AGENT_PROGRAM "${CODETOOLS_AGENT_DIR}/codetools_agent-linux-${CODETOOLS_AGENT_CPU}")
    add_custom_command(OUTPUT "${CODETOOLS_AGENT_PROGRAM}"
        # --cd takes a Windows folder; the script gets the other one relative to it.
        COMMAND ${wsl_command} --cd "${CMAKE_BINARY_DIR}" --exec sh -c "exec sh \"$(wslpath -u '${CMAKE_CURRENT_SOURCE_DIR}')/src/agent/build.sh\" agents tests"
        DEPENDS ${agent_depends} ${AGENT_TEST_SOURCES}
        COMMENT "Building codetools_agent for Linux ${CODETOOLS_AGENT_CPU} in WSL"
        VERBATIM)
    list(APPEND CODETOOLS_AGENT_PROGRAMS "${CODETOOLS_AGENT_PROGRAM}")
endif()

# For a Mac. zig has Apple's headers and signs the program as Apple's linker does (ad hoc), so no Mac is needed.
option(CPPCODETOOLS_AGENT_MAC "Build codetools_agent for arm64 Macs, with zig" ON)
find_program(CPPCODETOOLS_ZIG zig HINTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/zig/.venv/Lib/site-packages/ziglang" DOC "zig, which builds codetools_agent for Macs")
if(CPPCODETOOLS_AGENT_MAC AND CPPCODETOOLS_ZIG)
    set(agent_mac "${CODETOOLS_AGENT_DIR}/codetools_agent-macos-arm64")
    set(agent_newui "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/newui/3rdparty")
    set(agent_zig ${CMAKE_COMMAND} -E env "ZIG_GLOBAL_CACHE_DIR=${CMAKE_BINARY_DIR}/zig" "ZIG_LOCAL_CACHE_DIR=${CMAKE_BINARY_DIR}/zig"
        "${CPPCODETOOLS_ZIG}" c++ -target aarch64-macos.13.0 -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers
        -I${CMAKE_CURRENT_SOURCE_DIR}/include -I${CMAKE_CURRENT_SOURCE_DIR}/src/agent -isystem ${agent_newui}/json5/include)
    add_custom_command(OUTPUT "${agent_mac}"
        COMMAND ${agent_zig} ${AGENT_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src/agent/main.cpp -o "${agent_mac}"
        DEPENDS ${agent_depends}
        COMMENT "Building codetools_agent for arm64 Macs with zig"
        VERBATIM)
    list(APPEND CODETOOLS_AGENT_PROGRAMS "${agent_mac}")
    # agent_tests for a Mac, to be copied there and run: only when asked for.
    add_custom_target(agent_tests_mac
        COMMAND ${agent_zig} -isystem ${agent_newui}/googletest/googletest/include -I${agent_newui}/googletest/googletest ${AGENT_SOURCES} ${AGENT_TEST_SOURCES}
            ${agent_newui}/googletest/googletest/src/gtest-all.cc ${agent_newui}/googletest/googletest/src/gtest_main.cc -o "${CMAKE_BINARY_DIR}/agent_tests-macos-arm64"
        COMMENT "Building agent_tests for arm64 Macs with zig"
        VERBATIM)
elseif(CPPCODETOOLS_AGENT_MAC)
    message(STATUS "codetools_agent for Macs is not built: no zig (tools/zig/requirements.txt says how to get it)")
endif()

if(CODETOOLS_AGENT_PROGRAMS)
    add_custom_target(codetools_agent DEPENDS ${CODETOOLS_AGENT_PROGRAMS})
endif()
