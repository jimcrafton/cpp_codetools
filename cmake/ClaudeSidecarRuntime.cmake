# Builds the Claude panel sidecar's Python runtime (docs/ide-claude-panel-plan.md §2): a pinned, checksummed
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
                            "to leave the panel out.")
    endif()
endif()

file(REMOVE_RECURSE "${DEST}/python" "${DEST}/extract")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${DEST}/extract")
if(NOT EXISTS "${DEST}/extract/python/python.exe")
    message(FATAL_ERROR "Claude panel: ${archiveName} has no python/python.exe")
endif()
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
