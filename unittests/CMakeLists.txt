find_package(Threads REQUIRED)

# classmodel_tests - the class model and its rule table, with a hand-made provider (no libclang).
add_executable(classmodel_tests test_classmodel.cpp test_diagram.cpp)
target_link_libraries(classmodel_tests PRIVATE classmodel GTest::gtest_main)

# cmakemodel_tests - the File API reader, against a small hand-written reply and (when it has one) this
# repo's own build tree. A separate executable: it needs neither libclang nor newui.
add_executable(cmakemodel_tests test_cmakemodel.cpp test_cmake_editor.cpp test_new_target.cpp)
target_link_libraries(cmakemodel_tests PRIVATE cmakemodel GTest::gtest_main)
target_compile_definitions(cmakemodel_tests PRIVATE
    CMAKEMODEL_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/cmake_fileapi"
    CMAKEMODEL_REPO_BUILD_DIR="${CMAKE_BINARY_DIR}"
    CMAKE_EDITOR_REPO_ROOT="${CMAKE_SOURCE_DIR}")

add_executable(cpptools_tests
    test_parser.cpp
    test_semantictokens.cpp
    test_compileflags.cpp
    test_projectindex.cpp
    test_includeanalysis.cpp
    test_completionsession.cpp
    test_quarantine.cpp
    test_localfiles.cpp
    test_classprovider.cpp
)

target_compile_definitions(cpptools_tests PRIVATE CPPTOOLS_TEST_REPO_ROOT="${CMAKE_SOURCE_DIR}")

target_link_libraries(cpptools_tests PRIVATE cpptools GTest::gtest_main Threads::Threads)

cpptools_copy_libclang_dll(cpptools_tests)

include(GoogleTest)
gtest_discover_tests(cpptools_tests)

# cpptools_codegen's own tests - a separate executable, not folded into cpptools_tests above,
# since it links Clang's much heavier LibTooling/AST/ASTMatchers libraries (see the root
# CMakeLists.txt's own "Clang LibTooling - Dependency" section) that cpptools_tests has no need
# of and that meaningfully slow down its link. Also links plain cpptools (libclang) - the
# ClassBuilder round-trip test feeds generated text back through cpptools::Parser to prove it
# actually parses, per bluesky/cpp-codegen-plan.md's own "Testing approach" section, not just
# trusting the builder's own string-building logic.
add_executable(cpptools_codegen_tests
    test_codegen.cpp
    test_methodbuilder.cpp
    test_classbuilder.cpp
    test_methodinsertion.cpp
    test_accessmerge.cpp
    test_memberedits.cpp
    test_projectedits.cpp
    test_delegatewiring.cpp
    test_fieldinsertion.cpp
    test_controllerwiring.cpp
    test_controllerwiring_newui.cpp
    test_delegatebindings.cpp
)

target_link_libraries(cpptools_codegen_tests PRIVATE cpptools_codegen cpptools GTest::gtest_main Threads::Threads)

# test_controllerwiring_newui.cpp reparses generated controllers against the REAL newui headers
# (libclang with these -I paths), '|'-separated so one definition carries them all.
target_compile_definitions(cpptools_codegen_tests PRIVATE
    CODEGEN_TEST_NEWUI_INCLUDES="${newui_SOURCE_DIR}/include|${newui_BINARY_DIR}/include|${newui_SOURCE_DIR}/3rdparty/json5/include|${newui_SOURCE_DIR}/3rdparty/blend2d")
cpptools_copy_libclang_dll(cpptools_codegen_tests)

# cpptools_analysis's tests: macros and templates, on in-memory files.
add_executable(cpptools_analysis_tests
    test_macroanalysis.cpp
    test_templateanalysis.cpp
    test_coffobj.cpp
)
target_link_libraries(cpptools_analysis_tests PRIVATE cpptools_analysis GTest::gtest_main Threads::Threads)
# data/box_msvc.obj: a real MSVC object (see test_templateanalysis.cpp).
target_compile_definitions(cpptools_analysis_tests PRIVATE ANALYSIS_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

# The lex library's checks (from lexer-base) - their CHECK macro reports through GoogleTest, see
# lex/test_util.h.
add_executable(lex_tests
    lex/lex_tests.cpp
    lex/lexer_base_tests.cpp
    lex/json5_lexer_tests.cpp
    lex/cpp_lexer_tests.cpp
    lex/cpp_loops_tests.cpp
    lex/json5_parser_tests.cpp
    lex/json5_edit_tests.cpp
    lex/json5_diff_tests.cpp
    lex/json5_presentation_tests.cpp
    lex/highlight_tests.cpp
    lex/document_highlighter_tests.cpp
    lex/cmake_lexer_tests.cpp
    lex/cmake_parser_tests.cpp
    lex/bob_lexer_tests.cpp
    lex/python_lexer_tests.cpp)
target_link_libraries(lex_tests PRIVATE lex GTest::gtest_main Threads::Threads)
# The CMake tests read this repo's own CMakeLists.txt.
target_compile_definitions(lex_tests PRIVATE CMAKE_LEXER_TEST_ROOT="${CMAKE_SOURCE_DIR}")
# The bob tests read bob's own programs from its checkout (skipped when there is none) and compare with its bobc.
target_compile_definitions(lex_tests PRIVATE BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}")
if(MSVC)
    target_compile_options(lex_tests PRIVATE /utf-8)
endif()

# cppbuild_tests - presets, problem parsing, the process runner, and a real Ninja build of a tiny project (skipped
# when no Visual Studio with the C++ tools is installed).
add_executable(cppbuild_tests test_process_tree.cpp test_build.cpp test_build_backend.cpp test_installer.cpp test_bob_build.cpp test_bob_analysis.cpp test_bob_serve.cpp)
target_link_libraries(cppbuild_tests PRIVATE cppbuild GTest::gtest_main)
# The bob tests read bobc output captured from real runs, and build with a real bobc when the bob checkout has one.
target_compile_definitions(cppbuild_tests PRIVATE BOB_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bob" BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}"
    WINSTALLER_TEST_ROOT="${CPPCODETOOLS_WINSTALLER_ROOT}" CPPTOOLS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(MSVC)
    target_compile_options(cppbuild_tests PRIVATE /utf-8)
endif()
# A program of known use, for Process::usage().
add_executable(usage_load fixtures/usage_load/usage_load.cpp)
add_dependencies(cppbuild_tests usage_load)
target_compile_definitions(cppbuild_tests PRIVATE USAGE_LOAD_EXE="$<TARGET_FILE:usage_load>")

# profile_tests - the usage sampler and its history, and the joining and counting of a CPU recording, with made-up readings and events.
add_executable(profile_tests test_usage_sampler.cpp test_usage_history.cpp test_profile_trace.cpp test_profile_aggregate.cpp)
target_link_libraries(profile_tests PRIVATE profile GTest::gtest_main)

# profile_read_tests - recordings as files, a real one of a program with known shares (skipped without Visual Studio's collector), and the
# sampler with programs of its own. Run it alone: it measures CPU time.
add_subdirectory(fixtures/profile_load)
set(SAMPLED_NAME _optimized)
set(SAMPLED_FLAGS "/O2 /Ob2")
add_subdirectory(fixtures/sampled_load fixtures/sampled_load_optimized)
set(SAMPLED_NAME _plain)
set(SAMPLED_FLAGS "/Od /Ob0")
add_subdirectory(fixtures/sampled_load fixtures/sampled_load_plain)
add_executable(profile_read_tests test_profile_recording.cpp test_profile_sampler.cpp tempfolder.h)
target_link_libraries(profile_read_tests PRIVATE profile_read profile_sampler cppbuild GTest::gtest_main)
add_dependencies(profile_read_tests profile_load usage_load sampled_load_optimized sampled_load_plain)
target_compile_definitions(profile_read_tests PRIVATE SAMPLED_OPTIMIZED_EXE="$<TARGET_FILE:sampled_load_optimized>"
    SAMPLED_PLAIN_EXE="$<TARGET_FILE:sampled_load_plain>")
target_compile_definitions(profile_read_tests PRIVATE PROFILE_LOAD_EXE="$<TARGET_FILE:profile_load>" OTHER_PDB="$<TARGET_PDB_FILE:usage_load>")
if(MSVC)
    target_compile_options(profile_read_tests PRIVATE /utf-8)
endif()

# remote_tests - the hosts of docs/remote-host-plan.md, against WSL when there is one (wslssh.h: over ssh too).
add_executable(remote_tests test_remote.cpp test_remote_git.cpp test_remote_agent.cpp test_remote_push.cpp test_remote_folder.cpp test_remote_copy.cpp test_remote_build.cpp test_remote_link.cpp test_remote_debug.cpp test_remote_bob_debug.cpp test_remote_terminal.cpp test_remote_cores.cpp test_remote_headers.cpp remotehost.h remotescreen.h tempfolder.h wslssh.h)
target_compile_definitions(remote_tests PRIVATE AGENT_PROGRAMS="${CODETOOLS_AGENT_DIR}" DAP_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/dap")
if(TARGET codetools_agent)
    add_dependencies(remote_tests codetools_agent)
endif()
target_link_libraries(remote_tests PRIVATE remote cppdebug git cpptools GTest::gtest_main)
cpptools_copy_libclang_dll(remote_tests)
target_compile_definitions(remote_tests PRIVATE CLANG_HEADERS="${CPPCODETOOLS_CLANG_HEADERS}")
set(CPPCODETOOLS_BOB_LINUX_ROOT "${CPPCODETOOLS_BOB_ROOT}" CACHE PATH "For remote_tests: a bob checkout whose bobc and runtime are built, with -g for Linux")
target_compile_definitions(remote_tests PRIVATE BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}" BOB_LINUX_TEST_ROOT="${CPPCODETOOLS_BOB_LINUX_ROOT}")
if(MSVC)
    target_compile_options(remote_tests PRIVATE /utf-8)
endif()

# claudepanel_tests - SidecarHost against a scripted fake sidecar (also used by the GUI tests).
add_executable(fake_sidecar fake_sidecar.cpp)
target_link_libraries(fake_sidecar PRIVATE mcp)
add_executable(claudepanel_tests test_claude_sidecar.cpp test_claude_usage.cpp test_claude_context.cpp test_claude_log.cpp test_claude_conversation.cpp test_claude_approvals.cpp test_claude_tool_log.cpp test_claude_text_diff.cpp test_claude_problem_prompt.cpp test_claude_chips.cpp test_claude_store.cpp)
add_dependencies(claudepanel_tests fake_sidecar)
target_link_libraries(claudepanel_tests PRIVATE claudepanel claudeview paths GTest::gtest_main)
target_compile_definitions(claudepanel_tests PRIVATE FAKE_SIDECAR_EXE="$<TARGET_FILE:fake_sidecar>")
if(MSVC)
    target_compile_options(claudepanel_tests PRIVATE /utf-8)
endif()

# git_tests - parsers and patches, and the client on repositories the tests make (skipped without git).
add_executable(git_tests test_git.cpp test_git_history.cpp test_git_conflicts.cpp test_git_merge.cpp)
target_link_libraries(git_tests PRIVATE git paths GTest::gtest_main)
if(MSVC)
    target_compile_options(git_tests PRIVATE /utf-8)
endif()

# scripting_tests - the embedded interpreter, the console engine and the main-thread guards (src/scripting).
if(CPPTOOLS_SCRIPTING)
    add_executable(scripting_tests test_scriptconsole.cpp test_scriptide.cpp test_scriptusage.cpp)
    target_include_directories(scripting_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/scripting")
    target_link_libraries(scripting_tests PRIVATE scripting cpptools_pybind11 GTest::gtest_main)
    target_compile_definitions(scripting_tests PRIVATE PYTHON_HOME_DIR="${CPPTOOLS_PYTHON_HOME}"
        PYTHON_API_FILE="${CMAKE_CURRENT_SOURCE_DIR}/data/codetoolsPythonApi.txt")
    cpptools_copy_python_dlls(scripting_tests)
    if(MSVC)
        target_compile_options(scripting_tests PRIVATE /utf-8 /bigobj)
    endif()
endif()

# paths_tests - path classification (src/paths).
add_executable(paths_tests test_paths.cpp)
target_link_libraries(paths_tests PRIVATE paths GTest::gtest_main)

# ide_tests - the IDE's kept state (ide/Session, ide/Workspace), what F5 starts (ide/RunTarget), the Options
# catalog (ide/OptionsCatalog), New File (ide/NewFile), New Project's templates (ide/ProjectTemplates), the Products
# view's project models and the terminal (ide/terminal: a real shell, the VT parser and the grid): no window.
add_executable(ide_tests test_text_edits.cpp ../ide/hosts/TextEdits.cpp test_workspace_state.cpp test_run_target.cpp test_options_catalog.cpp test_pty_session.cpp
    test_new_file.cpp ../ide/NewFile.cpp
    test_bob_classes.cpp ../ide/BobClasses.cpp
    test_bob_symbols.cpp ../ide/BobSymbols.cpp
    test_project_model.cpp ../ide/BobProjectModel.cpp ../ide/CMakeProjectModel.cpp ../extension/NativeEditControls/ProjectModel.cpp
    test_project_templates.cpp ../ide/ProjectTemplates.cpp
    test_project_creator.cpp ../ide/ProjectCreator.cpp ../extension/NativeEditControls/CMakeEditService.cpp ../extension/NativeEditControls/DocumentEditService.cpp
    test_vt_parser.cpp test_terminal_grid.cpp ../ide/RunTarget.cpp ../ide/terminal/PtySession.cpp ../ide/terminal/Shell.cpp
    test_terminal_selection.cpp ../ide/terminal/TerminalSelection.cpp
    test_terminal_links.cpp ../ide/terminal/TerminalLinks.cpp
    test_terminal_profiles.cpp ../ide/terminal/TerminalProfiles.cpp
    test_command_match.cpp ../ide/terminal/CommandMatch.cpp
    test_command_run.cpp ../ide/terminal/FolderWatch.cpp
    test_terminal_search.cpp ../ide/terminal/TerminalSearch.cpp
    test_terminal_keys.cpp ../ide/terminal/TerminalKeys.cpp ../ide/terminal/TerminalPalette.cpp
    ../ide/terminal/TerminalGrid.cpp ../ide/terminal/Unicode.cpp ../ide/terminal/VtParser.cpp
    ../ide/Session.cpp ../ide/StateFile.cpp ../ide/Workspace.cpp ../ide/OptionsCatalog.cpp
    test_script_scope.cpp ../ide/scripting/ScriptScope.cpp
    test_fuzzy_matcher.cpp ../ide/FuzzyMatcher.cpp
    test_quick_pick.cpp ../ide/QuickPickModel.cpp
    test_references_model.cpp ../ide/ReferencesModel.cpp ../extension/NativeEditControls/SymbolQueries.cpp
    test_profile_recorder.cpp ../ide/profile/ProfileRecorder.cpp ../ide/profile/ProfileStore.cpp
    test_profile_layout.cpp test_profile_model.cpp ../ide/profile/ProfileModel.cpp ../ide/profile/ProfileSource.cpp ../ide/profile/ProfileLayout.cpp
    test_profile_code.cpp ../ide/profile/ProfileCode.cpp ../ide/profile/ProfileHeat.cpp
    test_profile_report.cpp ../ide/profile/ProfileReport.cpp
    test_profiling_build.cpp ../ide/profile/ProfilingBuild.cpp ../src/dbg/codeview.cpp
    test_program_usage_model.cpp ../ide/profile/ProgramUsageModel.cpp ../ide/profile/UsageText.cpp
    test_usage_marks.cpp ../ide/profile/OutputMarks.cpp ../ide/profile/UsageReport.cpp
    test_file_search.cpp ../ide/FileSearch.cpp
    test_diff_text.cpp ../ide/git/DiffText.cpp ../ide/git/Declarations.cpp
    test_history_model.cpp ../ide/git/HistoryModel.cpp
    test_merge_result_model.cpp ../ide/git/MergeResultModel.cpp
    test_toolbars.cpp ../ide/CommandsController.cpp ../ide/ToolbarTray.cpp ../ide/ToolbarsController.cpp ../extension/NativeEditControls/HoverTooltip.cpp)
target_include_directories(ide_tests PRIVATE "${CMAKE_SOURCE_DIR}/ide" "${CMAKE_SOURCE_DIR}/include" "${CMAKE_SOURCE_DIR}/extension/NativeEditControls")
target_link_libraries(ide_tests PRIVATE newui bcrypt profile paths cppbuild classmodel claudepanel cmakemodel lex git remote cpptools cpptools_codegen GTest::gtest_main)
cpptools_copy_libclang_dll(ide_tests)
add_dependencies(ide_tests paths_tests)   # test_pty_session runs it for its colours
add_executable(profile_stub fixtures/profile_stub.cpp)   # test_profile_recorder: the collector
add_dependencies(ide_tests profile_stub profile_load codetools_profile codetools_collector)
target_compile_definitions(ide_tests PRIVATE COLOUR_TEST_EXE="$<TARGET_FILE:paths_tests>"
    PROFILE_STUB_EXE="$<TARGET_FILE:profile_stub>" PROFILE_LOAD_EXE="$<TARGET_FILE:profile_load>" PROFILE_TOOL_EXE="$<TARGET_FILE:codetools_profile>"
    COLLECTOR_EXE="$<TARGET_FILE:codetools_collector>"
    TERMINAL_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/terminal"
    IDE_TEST_TEMPLATES="${CMAKE_SOURCE_DIR}/ide/Resources/templates" NEWUI_TEST_ROOT="${newui_SOURCE_DIR}" BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}")
if(MSVC)
    target_compile_options(ide_tests PRIVATE /utf-8)
endif()

# cppdebug_tests - the debugger session against a small real debuggee (fixtures/debug_target).
add_executable(cppdebug_fixture fixtures/debug_target/target.cpp)
set_target_properties(cppdebug_fixture PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
if(MSVC)
    target_compile_options(cppdebug_fixture PRIVATE /Zi /Od /JMC-)
    target_link_options(cppdebug_fixture PRIVATE /DEBUG)
endif()

add_library(cppdebug_fixture_dll SHARED fixtures/debug_target/dll.cpp)
set_target_properties(cppdebug_fixture_dll PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
if(MSVC)
    target_compile_options(cppdebug_fixture_dll PRIVATE /Zi /Od /JMC-)
    target_link_options(cppdebug_fixture_dll PRIVATE /DEBUG)
endif()

# Breakpoint placement: a line with code in several places, two files with one name, lines without code.
add_executable(cppdebug_lines_fixture fixtures/debug_target/lines/main.cpp fixtures/debug_target/lines/one.cpp
    fixtures/debug_target/lines/two.cpp fixtures/debug_target/lines/a/same.cpp fixtures/debug_target/lines/b/same.cpp)
set_target_properties(cppdebug_lines_fixture PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
if(MSVC)
    target_compile_options(cppdebug_lines_fixture PRIVATE /Zi /Od /JMC-)
    target_link_options(cppdebug_lines_fixture PRIVATE /DEBUG)
endif()

add_executable(cppdebug_tests test_dap_session.cpp test_debug_session.cpp test_debug_lines.cpp test_debug_bob.cpp test_debug_service.cpp test_debug_controller.cpp test_mcp.cpp
    test_mcp_policy.cpp test_mcp_path_arguments.cpp ../extension/NativeEditControls/DebugController.cpp ../ide/McpPolicy.cpp
    ../ide/McpTools.cpp)
add_dependencies(cppdebug_tests cppdebug_fixture cppdebug_fixture_dll cppdebug_lines_fixture)
target_link_libraries(cppdebug_tests PRIVATE cppdebug GTest::gtest_main Threads::Threads)
target_compile_definitions(cppdebug_tests PRIVATE
    DAP_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/dap"
    DEBUG_FIXTURE_EXE="$<TARGET_FILE:cppdebug_fixture>"
    DEBUG_FIXTURE_DLL_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_target/dll.cpp"
    DEBUG_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_target/target.cpp"
    DEBUG_LINES_EXE="$<TARGET_FILE:cppdebug_lines_fixture>"
    DEBUG_LINES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_target/lines"
    BOB_TEST_ROOT="${CPPCODETOOLS_BOB_ROOT}")
cppdebug_copy_dbgeng(cppdebug_tests)

# PropertyEditor (extension/NativeEditControls/) needs real newui::reflection
# types - a separate executable from cpptools_tests (which doesn't link
# newui at all) rather than adding that dependency there.
#
# test_designer_editor.cpp additionally pulls in NativeEditor.h (via
# DesignerEditor.h), which needs the VS SDK headers (vsshell.h/wil/com.h) -
# same VSEXT_INCLUDES/compile definitions/link libs testharness's own
# NativeEditor.cpp/DesignerEditor.cpp/TextEncoding.cpp/Logging.cpp compile
# uses (root CMakeLists.txt), not just cpptools+newui like the plain
# PropertyEditor/ComponentEditor tests need.
add_executable(nativeeditcontrols_tests
    test_property_editor.cpp
    test_gradient_editor_dialog.cpp
    test_color_editor_dialog.cpp
    test_color_picker.cpp
    test_component_editor.cpp
    test_designer_clipboard.cpp
    test_designer_arrange.cpp
    test_designer_undo.cpp
    test_menu_designer_lifecycle.cpp
    test_designer_components.cpp
    test_designer_script.cpp
    test_designer_editor.cpp
    test_document_tabs.cpp
    test_class_edits.cpp
    test_member_edit_backend.cpp
    test_delegate_chips.cpp
    test_issue_peek.cpp
    test_hover_tooltip.cpp
    test_include_graph_layout.cpp
    test_font_catalog.cpp
    test_fonts_model.cpp
    test_host_location_opener.cpp
    test_settings.cpp
    test_editor_appearance.cpp
    test_explorer_model.cpp
    test_object_lookup.cpp
    test_project_explorer.cpp
    test_header_flags.cpp
    test_editor_file_kinds.cpp
    test_editor_large_files.cpp
    test_editor_typing.cpp
    test_completion_list.cpp
    test_completion_unit.cpp
    test_host_services.cpp
    test_problem_list.cpp
    test_cpp_editor.cpp
    test_code_format.cpp
    test_highlight_document.cpp
    test_find_engine.cpp
    test_symbol_queries.cpp
    test_header_source.cpp
    test_document_edit_service.cpp
    test_cmake_edit_service.cpp
    test_host_editor_bridge.cpp
    test_codegen_edit_adapter.cpp
    test_wiring_request_builder.cpp
    test_controller_bindings.cpp
    test_controller_wiring_action.cpp
    test_new_controller_dialog.cpp
    test_grid_tracks_editor_dialog.cpp
    test_debug_dialogs.cpp
    test_debug_panels.cpp
    test_include_manager.cpp
    test_include_planner.cpp
    test_delegate_rows.cpp
    test_find_replace_controller.cpp
    test_workspace.cpp
    test_canvas_well.cpp
    test_toolbox_registry.cpp
    test_toolbox.cpp
    test_view_style_registry.cpp
    test_callout_placement.cpp
    test_color_choices.cpp
    test_view_designer_controller.cpp
    test_view_designer_model.cpp
    test_properties_model.cpp
    test_property_item.cpp
    test_properties_grid.cpp
    test_properties_panel.cpp
    test_document_outline.cpp
    test_selection_overlay.cpp
    test_layout_editing_policy.cpp
    test_options_dialog.cpp ../ide/OptionsDialog.cpp ../ide/OptionsCatalog.cpp ../ide/StateFile.cpp ../ide/FontsColorsPage.cpp ../ide/FontsColorsModel.cpp
    ../ide/terminal/CommandMatch.cpp
)
target_include_directories(nativeeditcontrols_tests PRIVATE "${CMAKE_SOURCE_DIR}/ide" "${CMAKE_SOURCE_DIR}/extension/NativeEditControls")

target_link_libraries(nativeeditcontrols_tests PRIVATE nativeeditcontrols_core cppbuild GTest::gtest_main Threads::Threads)
# The explorer tests copy the hand-written CMake File API reply.
target_compile_definitions(nativeeditcontrols_tests PRIVATE EXPLORER_TEST_FIXTURES="${CMAKE_SOURCE_DIR}/unittests/fixtures/cmake_fileapi")

cpptools_copy_libclang_dll(nativeeditcontrols_tests)
# test_debug_panels.cpp runs the cppdebug fixture to a breakpoint.
add_dependencies(nativeeditcontrols_tests cppdebug_fixture)
target_compile_definitions(nativeeditcontrols_tests PRIVATE
    DEBUG_FIXTURE_EXE="$<TARGET_FILE:cppdebug_fixture>"
    DEBUG_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/debug_target/target.cpp")
cppdebug_copy_dbgeng(nativeeditcontrols_tests)

# The real Resources/ the tests resolve icon paths against (ToolboxRegistry/ToolboxController tests, e.g.).
cpptools_copy_resources(nativeeditcontrols_tests editor "${CMAKE_SOURCE_DIR}/extension/NativeEditControls/Resources")
cpptools_copy_resources(nativeeditcontrols_tests ide "${CMAKE_SOURCE_DIR}/ide/Resources")
