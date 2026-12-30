# Runs at the start of codetools' own install (cmake/install.cmake sets the CODETOOLS_ variables): refuses a build that people
# mustn't get, and says which version it is. An MSI has three numbers, major.minor.(release * 10000 + build): build starts again
# after 9999. Build > Build Installer and tools/installer/package.py read it from installer/version.txt ("version": "build").
if(NOT CMAKE_INSTALL_CONFIG_NAME STREQUAL "Release")
    message(FATAL_ERROR "codetools ships from a Release build, not ${CMAKE_INSTALL_CONFIG_NAME}: pick the preset \"Installer\"")
endif()
if(CODETOOLS_GUI_AUTOMATION)
    message(FATAL_ERROR "this build has the GUI test automation, which lets other programs drive the IDE: pick the preset \"Installer\"")
endif()
if(NOT EXISTS "${CODETOOLS_WINSTALLER}")
    message(FATAL_ERROR "no winstaller.exe to ship: build ${CODETOOLS_WINSTALLER} (or set CPPCODETOOLS_WINSTALLER_ROOT)")
endif()
# In a program with the static Debug runtime, which a Debug winstaller.exe has.
file(STRINGS "${CODETOOLS_WINSTALLER}" debugRuntime REGEX "Run-Time Check Failure" LIMIT_COUNT 1)
if(debugRuntime)
    message(FATAL_ERROR "${CODETOOLS_WINSTALLER} is a Debug build, and it ships with codetools")
endif()

file(READ "${CODETOOLS_BUILD_DIR}/include/cpptools/version.h" header)
foreach(part MAJOR MINOR RELEASE BUILD)
    if(NOT header MATCHES "#define CPPTOOLS_VERSION_${part} ([0-9]+)")
        message(FATAL_ERROR "version.h has no CPPTOOLS_VERSION_${part}")
    endif()
    set(${part} "${CMAKE_MATCH_1}")
endforeach()
math(EXPR last "${RELEASE} * 10000 + ${BUILD}")
if(last GREATER 65535)
    message(FATAL_ERROR "${MAJOR}.${MINOR}.${RELEASE}.${BUILD} doesn't fit an MSI version, whose third number ends at 65535. "
        "Raise the minor version in VERSION.state and start again from release 0.")
endif()
file(WRITE "${CODETOOLS_BUILD_DIR}/installer/version.txt" "${MAJOR}.${MINOR}.${last}\n")
