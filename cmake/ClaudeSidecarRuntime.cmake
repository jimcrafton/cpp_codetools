# Builds the bundled Python runtime, the Claude panel's sidecar (docs/ide-claude-panel-plan.md §2) and the one
# src/scripting embeds: a pinned, checksummed
# python-build-standalone with the hash-locked wheels of tools/claude_panel/requirements.lock. Script mode:
#   cmake -DURL=... -DSHA256=... -DLOCK=... -DDEST=<dir> -DSTAMP=<file> -P ClaudeSidecarRuntime.cmake
# Does nothing when STAMP already names this URL and lock. Needs the network only for that first run.
foreach(var URL SHA256 LOCK DEST STAMP)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "ClaudeSidecarRuntime: ${var} not set")
    endif()
endforeach()

file(SHA256 "${LOCK}" lockHash)
set(want "${URL}|${SHA256}|${lockHash}")
if(EXISTS "${STAMP}" AND EXISTS "${DEST}/python/python.exe")
    file(READ "${STAMP}" have)
    if(have STREQUAL want)
        return()
    endif()
endif()

get_filename_component(archiveName "${URL}" NAME)
string(REPLACE "%2B" "+" archiveName "${archiveName}")
set(archive "${DEST}/download/${archiveName}")
if(EXISTS "${archive}")
    file(SHA256 "${archive}" got)
    if(NOT got STREQUAL SHA256)
        file(REMOVE "${archive}")
    endif()
endif()
if(NOT EXISTS "${archive}")
    message(STATUS "Claude panel: downloading ${archiveName}")
    file(DOWNLOAD "${URL}" "${archive}" EXPECTED_HASH SHA256=${SHA256} STATUS status TLS_VERIFY ON)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        file(REMOVE "${archive}")
        message(FATAL_ERROR "Claude panel: cannot download ${URL}: ${status}. Build with -DCPPTOOLS_CLAUDE_PANEL=OFF "
                            "-DCPPTOOLS_SCRIPTING=OFF to leave Python out.")
    endif()
endif()

file(REMOVE_RECURSE "${DEST}/python" "${DEST}/extract")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${DEST}/extract")
# python.exe runs the sidecar; the rest is for embedding.
foreach(needed python.exe python313.dll python3.dll include/Python.h libs/python313.lib Lib/os.py)
    if(NOT EXISTS "${DEST}/extract/python/${needed}")
        message(FATAL_ERROR "Bundled Python: ${archiveName} has no python/${needed}")
    endif()
endforeach()
file(RENAME "${DEST}/extract/python" "${DEST}/python")
file(REMOVE_RECURSE "${DEST}/extract")

message(STATUS "Claude panel: installing the locked wheels")
execute_process(
    COMMAND "${DEST}/python/python.exe" -I -m pip install --require-hashes --only-binary=:all: --no-deps
            --disable-pip-version-check --no-warn-script-location -r "${LOCK}"
    RESULT_VARIABLE pipResult)
if(NOT pipResult EQUAL 0)
    message(FATAL_ERROR "Claude panel: pip could not install ${LOCK} (exit ${pipResult})")
endif()
file(WRITE "${STAMP}" "${want}")
