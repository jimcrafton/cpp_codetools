# The one bundled Python (docs/feature-roadmap.md, feature 37): a pinned, checksummed python-build-standalone CPython with the
# Claude panel's hash-locked wheels, at claude/python next to the exe. The Claude panel runs it as its sidecar and
# src/scripting embeds it. Built once per build tree (ClaudeSidecarRuntime.cmake), at build time: nothing here may need its
# files at configure time, so pybind11 is not given to FindPython.
set(CPPTOOLS_PYTHON_URL
    "https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.13.18%2B20261215-x86_64-pc-windows-msvc-install_only_stripped.tar.gz")
set(CPPTOOLS_PYTHON_SHA256 "8eeb270d51cc9cd544cb6c314719f170b251859b61016ec7915494d016ef5932")
set(CPPTOOLS_PYTHON_RUNTIME "${CMAKE_BINARY_DIR}/claude_runtime")
set(CPPTOOLS_PYTHON_HOME "${CPPTOOLS_PYTHON_RUNTIME}/python")
set(CPPTOOLS_PYTHON_LOCK "${CMAKE_CURRENT_SOURCE_DIR}/tools/claude_panel/requirements.lock")

add_custom_command(
    OUTPUT "${CPPTOOLS_PYTHON_RUNTIME}/stamp.txt"
    BYPRODUCTS "${CPPTOOLS_PYTHON_HOME}/libs/python313.lib" "${CPPTOOLS_PYTHON_HOME}/python313.dll" "${CPPTOOLS_PYTHON_HOME}/python3.dll"
    COMMAND ${CMAKE_COMMAND} -DURL=${CPPTOOLS_PYTHON_URL} -DSHA256=${CPPTOOLS_PYTHON_SHA256}
            -DLOCK=${CPPTOOLS_PYTHON_LOCK} -DDEST=${CPPTOOLS_PYTHON_RUNTIME} -DSTAMP=${CPPTOOLS_PYTHON_RUNTIME}/stamp.txt
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ClaudeSidecarRuntime.cmake"
    DEPENDS "${CPPTOOLS_PYTHON_LOCK}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ClaudeSidecarRuntime.cmake"
    COMMENT "Bundled Python runtime"
    VERBATIM)
add_custom_target(claude_runtime DEPENDS "${CPPTOOLS_PYTHON_RUNTIME}/stamp.txt")
set_target_properties(claude_runtime PROPERTIES FOLDER runtime)

# As cpptools_runtime_copy(), of something in the bundled Python: the copy waits for it.
function(cpptools_python_copy target key source directory)
    cpptools_runtime_copy(${target} ${key} "${source}" "${directory}")
    get_target_property(binaryDir ${target} BINARY_DIR)
    string(MD5 hash "${binaryDir}")
    string(SUBSTRING "${hash}" 0 8 hash)
    add_dependencies(runtime_${key}_${hash} claude_runtime)
endfunction()

# The bundled Python next to target, for the sidecar and the embedded interpreter.
function(cpptools_copy_python_home target)
    cpptools_python_copy(${target} claude_python "${CPPTOOLS_PYTHON_HOME}" claude/python)
endfunction()

# Every executable that links `scripting` needs the interpreter's DLLs next to it.
function(cpptools_copy_python_dlls target)
    if(CPPTOOLS_SCRIPTING)
        cpptools_python_copy(${target} python313_dll "${CPPTOOLS_PYTHON_HOME}/python313.dll" "")
        cpptools_python_copy(${target} python3_dll "${CPPTOOLS_PYTHON_HOME}/python3.dll" "")
    endif()
endfunction()

# pybind11 (3rdparty/pybind11, 3.1.0, headers only) on the bundled Python. pybind11 undefines _DEBUG around Python.h, so a
# Debug build links python313.lib too; Python.h names that library itself, hence the link directory.
add_library(cpptools_pybind11 INTERFACE)
target_include_directories(cpptools_pybind11 SYSTEM INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/pybind11/include" "${CPPTOOLS_PYTHON_HOME}/include")
target_link_directories(cpptools_pybind11 INTERFACE "${CPPTOOLS_PYTHON_HOME}/libs")
target_link_libraries(cpptools_pybind11 INTERFACE "${CPPTOOLS_PYTHON_HOME}/libs/python313.lib")
add_dependencies(cpptools_pybind11 claude_runtime)

# cmake --install <build dir> --prefix <folder> [--component python]: the bundled Python without what neither the sidecar nor
# the embedded interpreter uses. python.exe, its DLLs and site-packages stay: the sidecar runs on them.
if(CPPTOOLS_CLAUDE_PANEL OR CPPTOOLS_SCRIPTING)
    install(DIRECTORY "${CPPTOOLS_PYTHON_HOME}/" DESTINATION claude/python COMPONENT python
        REGEX "/python/(include|libs|tcl|Scripts)$" EXCLUDE
        REGEX "/python/Lib/(test|idlelib|tkinter|turtledemo|ensurepip|venv|lib2to3|pydoc_data)$" EXCLUDE
        REGEX "/site-packages/(pip|pip-[^/]*)$" EXCLUDE
        # The SDK's own claude.exe isn't ours to give out: the panel uses the user's (claude_panel.py, find_engine).
        REGEX "/claude_agent_sdk/_bundled$" EXCLUDE
        PATTERN "__pycache__" EXCLUDE
        PATTERN "pythonw.exe" EXCLUDE
        PATTERN "_test*.pyd" EXCLUDE
        PATTERN "_tkinter.pyd" EXCLUDE
        PATTERN "tcl*.dll" EXCLUDE
        PATTERN "tk*.dll" EXCLUDE)
    install(FILES "${CPPTOOLS_PYTHON_HOME}/LICENSE.txt" DESTINATION licenses RENAME python-LICENSE.txt COMPONENT python)
endif()
if(CPPTOOLS_SCRIPTING)
    install(FILES "${CPPTOOLS_PYTHON_HOME}/python313.dll" "${CPPTOOLS_PYTHON_HOME}/python3.dll" DESTINATION . COMPONENT python)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/pybind11/LICENSE" DESTINATION licenses RENAME pybind11-LICENSE.txt COMPONENT python)
endif()
