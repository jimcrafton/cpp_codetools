# What the installer ships, beside the bundled Python (component `python`, cmake/python.cmake). Build > Build Installer (preset
# "Installer") and tools/installer/package.py install both components into an empty folder and build the MSI from it.
#
#   cmake --install <build dir> --prefix <folder> --component codetools
#
# Everything is named here on purpose: the build folder also holds tests, symbols and leftovers. Something new that the IDE
# looks for beside its exe needs a line here too.

install(CODE "set(CODETOOLS_BUILD_DIR \"${CMAKE_BINARY_DIR}\")
set(CODETOOLS_GUI_AUTOMATION \"${CPPTOOLS_GUI_AUTOMATION}\")
set(CODETOOLS_WINSTALLER \"${CPPCODETOOLS_WINSTALLER}\")" COMPONENT codetools)
install(SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/installcheck.cmake" COMPONENT codetools)

install(TARGETS codetools codetools_mcp codetools_askpass codetools_profile codetools_collector RUNTIME DESTINATION . COMPONENT codetools)
install(FILES "${CPPCODETOOLS_LIBCLANG_DLL}" DESTINATION . COMPONENT codetools)
install(DIRECTORY "${CPPCODETOOLS_CLANG_HEADERS}/" DESTINATION clang/include COMPONENT codetools)
# For Build Installer in the installed IDE.
install(PROGRAMS "${CPPCODETOOLS_WINSTALLER}" DESTINATION . COMPONENT codetools)

# The programs for remote hosts: what this build made, and what was built elsewhere and put there (cmake/agent.cmake).
install(DIRECTORY "${CODETOOLS_AGENT_DIR}/" DESTINATION agents COMPONENT codetools FILES_MATCHING PATTERN "codetools_agent-*" PATTERN "*.new" EXCLUDE)

# The debugger engine, as cppdebug_copy_dbgeng() puts it beside the exe. Missing files stop the install, not the build.
foreach(dll dbgeng.dll dbghelp.dll dbgcore.dll dbgmodel.dll symsrv.dll)
    install(FILES "${CPPDEBUG_DBGENG_DIR}/${dll}" DESTINATION . COMPONENT codetools)
endforeach()
install(DIRECTORY "${CPPDEBUG_DBGENG_DIR}/Visualizers" DESTINATION . COMPONENT codetools)

# The editors' resources, without the designer's test forms and their controllers.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls/Resources/" DESTINATION Resources COMPONENT codetools
    PATTERN "*.bak" EXCLUDE
    REGEX "/Resources/[^/]*Controller\\.h$" EXCLUDE
    REGEX "/Resources/(s1|new1|new2|foobar1)\\.newui$" EXCLUDE)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/ide/Resources/" DESTINATION Resources COMPONENT codetools
    PATTERN "*.bak" EXCLUDE)
install(FILES "${newui_SOURCE_DIR}/Resources/textinputdialog.newui" DESTINATION Resources COMPONENT codetools)

if(CPPTOOLS_CLAUDE_PANEL)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/tools/claude_panel/claude_panel.py" DESTINATION claude COMPONENT codetools)
endif()

# The VC++ runtime beside the exe, so a clean machine needs no redistributable.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)
if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
    message(WARNING "install: the VC++ runtime was not found; an installed codetools would need the redistributable")
endif()
install(FILES ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} DESTINATION . COMPONENT codetools)
