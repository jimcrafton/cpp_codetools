# codetools_agent for Linux hosts (src/agent), built with the C++ compiler and CMake of a WSL distribution into <bin>/agents. Without them the IDE is
# built without a helper program, and says so when a host needs one. One for another CPU, or for a Mac, is built there with src/agent/build.sh and
# put into the same folder.
set(CPPCODETOOLS_AGENT_WSL "" CACHE STRING "The WSL distribution that builds codetools_agent; empty: the default one")
option(CPPCODETOOLS_AGENT "Build codetools_agent for Linux hosts, through WSL" ON)
set(CODETOOLS_AGENT_DIR "${CMAKE_BINARY_DIR}/agents")
file(MAKE_DIRECTORY "${CODETOOLS_AGENT_DIR}")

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
    file(GLOB agent_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/agent/* ${CMAKE_CURRENT_SOURCE_DIR}/include/remote/*.h)
    add_custom_command(OUTPUT "${CODETOOLS_AGENT_PROGRAM}"
        # --cd takes a Windows folder; the script gets the other one relative to it.
        COMMAND ${wsl_command} --cd "${CMAKE_BINARY_DIR}" --exec sh -c "exec sh \"$(wslpath -u '${CMAKE_CURRENT_SOURCE_DIR}')/src/agent/build.sh\" agents tests"
        DEPENDS ${agent_sources}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/build/process_posix.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/build/text.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/build/lines.h ${CMAKE_CURRENT_SOURCE_DIR}/include/build/process.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/mcp/json.cpp ${CMAKE_CURRENT_SOURCE_DIR}/include/mcp/json.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/remote/link.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/remote/sha256.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/remote/work.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/unittests/test_agent_posix.cpp ${CMAKE_CURRENT_SOURCE_DIR}/unittests/test_agent_folder.cpp ${CMAKE_CURRENT_SOURCE_DIR}/unittests/test_agent_watch.cpp ${CMAKE_CURRENT_SOURCE_DIR}/unittests/test_remote_link.cpp
        COMMENT "Building codetools_agent for Linux ${CODETOOLS_AGENT_CPU} in WSL"
        VERBATIM)
    add_custom_target(codetools_agent DEPENDS "${CODETOOLS_AGENT_PROGRAM}")
endif()
