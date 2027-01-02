cmake_minimum_required(VERSION 3.24)
project(cpp_codetools VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Version header (Major.Minor.Release.Build)
# ============================================
# Same scheme as newui's own (see cmake/GenerateVersion.cmake, which mirrors
# D:\code\newui\cmake\GenerateVersion.cmake) - Build advances by 1 every time the project is
# *built*, not just configured, via a custom target with no declared OUTPUT so every generator
# (Ninja, MSBuild, Make) treats it as always out-of-date and reruns it on every build. Build rolls
# over at 9999 into Release, Release rolls over at 999 into Minor, Minor rolls over at 99 into
# Major - so Major/Minor/Release aren't fixed at configure time either; they're state that can
# change purely from accumulated builds. That state is persisted in VERSION.state at the repo
# root - deliberately a *tracked* source-tree file, not a build-tree one, so version progression
# survives a build/ wipe-and-reconfigure. project(VERSION) above only seeds VERSION.state the very
# first time it's created.
# Product-metadata fields carried alongside the Major.Minor.Release.Build tuple in VERSION.state
# (see cmake/GenerateVersion.cmake) - only used to seed VERSION.state the very first time it
# doesn't exist yet; every build after that just carries forward whatever's already on disk there
# (hand-edit VERSION.state directly to change these, not these defaults).
set(CPPCODETOOLS_AUTHOR "Jim Crafton")
set(CPPCODETOOLS_COPYRIGHT "Copyright (c) 2026 Jim Crafton. All rights reserved.")
set(CPPCODETOOLS_PRODUCT_NAME "codetools++")
set(CPPCODETOOLS_DESCRIPTION "codetools++ native edit control")

add_custom_target(cpptools_version ALL
    COMMAND ${CMAKE_COMMAND}
        -DINITIAL_MAJOR=${cpp_codetools_VERSION_MAJOR}
        -DINITIAL_MINOR=${cpp_codetools_VERSION_MINOR}
        -DINITIAL_RELEASE=${cpp_codetools_VERSION_PATCH}
        -DINITIAL_AUTHOR=${CPPCODETOOLS_AUTHOR}
        -DINITIAL_COPYRIGHT=${CPPCODETOOLS_COPYRIGHT}
        -DINITIAL_PRODUCT_NAME=${CPPCODETOOLS_PRODUCT_NAME}
        -DINITIAL_DESCRIPTION=${CPPCODETOOLS_DESCRIPTION}
        -DSTATE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/VERSION.state
        -DIN_FILE=${CMAKE_CURRENT_SOURCE_DIR}/include/cpptools/version.h.in
        -DOUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/include/cpptools/version.h
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateVersion.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/include/cpptools/version.h
    COMMENT "Generating cpptools/version.h (incrementing build number)"
    VERBATIM
)

# libclang - Dependency
# ======================
# Not vendored (unlike newui's blend2d/wil/json5/googletest) - libclang is a large, separately
# versioned LLVM install, not something to check into this repo. CPPCODETOOLS_LLVM_ROOT points at
# a standalone LLVM install - override with -DCPPCODETOOLS_LLVM_ROOT=... if yours isn't at the
# default.
#
# As of 2026-09-28 this is a from-source LLVM+Clang+clang-tools-extra build (llvmorg-23.1.2, built
# on a separate machine with -DLLVM_ENABLE_PROJECTS=clang;clang-tools-extra and no CRT override -
# the same /MD-by-default recipe already proven for D:\code\llvm-project-llvmorg-19.1.6 (see
# scratch-lang), then `cmake --install`'d and transferred here), not the plain official llvm.org
# binary release (`LLVM-*-win64.exe`) this used to point at - that release only ships libclang, no
# LibTooling/AST/ASTMatchers/Format libs or their CMake package files, which cpptools_codegen
# (below) needs. Deliberately reusing this one root for both rather than keeping the old binary
# release around separately - one LLVM version for the whole project.

# The defaults of this and the other dependency roots below are folders beside this checkout.
get_filename_component(CPPCODETOOLS_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

set(CPPCODETOOLS_LLVM_ROOT "${CPPCODETOOLS_DEPS_DIR}/LLVM-23.1.2" CACHE PATH
    "Root of an LLVM+Clang install containing include/clang-c, lib/libclang.lib, bin/libclang.dll, and (for cpptools_codegen) lib/cmake/clang's Clang CMake package")

# NO_CACHE: these must follow CPPCODETOOLS_LLVM_ROOT on every configure. Cached, they kept pointing
# at whatever the very first configure found (an old C:/Program Files/LLVM 19.1.0) after the root
# was moved to a newer install - the tests then ran a libclang too old for the current MSVC STL
# ("STL1000: expected Clang 20 or newer") while the headers/codegen libs came from the new one.
# (Entries cached by an older configure would otherwise still win, so drop them first.)
unset(CPPCODETOOLS_LIBCLANG_INCLUDE_DIR CACHE)
unset(CPPCODETOOLS_LIBCLANG_IMPLIB CACHE)
unset(CPPCODETOOLS_LIBCLANG_DLL CACHE)
find_path(CPPCODETOOLS_LIBCLANG_INCLUDE_DIR clang-c/Index.h NO_CACHE
    HINTS "${CPPCODETOOLS_LLVM_ROOT}/include")
find_library(CPPCODETOOLS_LIBCLANG_IMPLIB NAMES libclang NO_CACHE
    HINTS "${CPPCODETOOLS_LLVM_ROOT}/lib")
find_file(CPPCODETOOLS_LIBCLANG_DLL NAMES libclang.dll NO_CACHE
    HINTS "${CPPCODETOOLS_LLVM_ROOT}/bin")

if(NOT CPPCODETOOLS_LIBCLANG_INCLUDE_DIR OR NOT CPPCODETOOLS_LIBCLANG_IMPLIB OR NOT CPPCODETOOLS_LIBCLANG_DLL)
    message(FATAL_ERROR
        "libclang not found under CPPCODETOOLS_LLVM_ROOT='${CPPCODETOOLS_LLVM_ROOT}'. "
        "Install LLVM (https://github.com/llvm/llvm-project/releases) or pass "
        "-DCPPCODETOOLS_LLVM_ROOT=<path> pointing at your install.")
endif()

add_library(libclang::libclang SHARED IMPORTED)
set_target_properties(libclang::libclang PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${CPPCODETOOLS_LIBCLANG_INCLUDE_DIR}"
    IMPORTED_IMPLIB "${CPPCODETOOLS_LIBCLANG_IMPLIB}"
    IMPORTED_LOCATION "${CPPCODETOOLS_LIBCLANG_DLL}")

# Runtime files (DLLs, Visualizers, Resources) are copied by one custom target per output directory
# and item, which every binary there depends on - not by each binary's POST_BUILD: Ninja links
# binaries sharing a directory in parallel, and their copies into one Resources/ collided
# ("Permission denied").
get_property(CPPTOOLS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.26)
    set(CPPTOOLS_COPY_DIRECTORY copy_directory_if_different)
else()
    set(CPPTOOLS_COPY_DIRECTORY copy_directory)
endif()

# Copies a file (DIRECTORY empty) or a folder's contents (into DIRECTORY) next to target; with a fifth argument
# FILE, the one file `source` into DIRECTORY.
function(cpptools_runtime_copy target key source directory)
    get_target_property(binaryDir ${target} BINARY_DIR)
    set(dest "${binaryDir}")
    if(CPPTOOLS_MULTI_CONFIG)
        string(APPEND dest "/$<CONFIG>")
    endif()
    string(MD5 hash "${binaryDir}")
    string(SUBSTRING "${hash}" 0 8 hash)
    set(copyTarget "runtime_${key}_${hash}")
    if(NOT TARGET ${copyTarget})
        if(ARGC GREATER 4 AND ARGV4 STREQUAL "FILE")
            # One file into DIRECTORY next to target.
            get_filename_component(name "${source}" NAME)
            set(dest "${dest}/${directory}")
            set(copy ${CMAKE_COMMAND} -E copy_if_different "${source}" "${dest}/${name}")
        elseif(directory)
            set(copy ${CMAKE_COMMAND} -E ${CPPTOOLS_COPY_DIRECTORY} "${source}" "${dest}/${directory}")
        else()
            get_filename_component(name "${source}" NAME)
            set(copy ${CMAKE_COMMAND} -E copy_if_different "${source}" "${dest}/${name}")
        endif()
        add_custom_target(${copyTarget}
            COMMAND ${CMAKE_COMMAND} -E make_directory "${dest}"
            COMMAND ${copy}
            COMMENT "Copying ${key}"
            VERBATIM)
        set_target_properties(${copyTarget} PROPERTIES FOLDER runtime)
    endif()
    add_dependencies(${target} ${copyTarget})
endfunction()

# A folder's contents into Resources/ next to target (Bundle::resourcesDir() is <exe dir>/Resources).
function(cpptools_copy_resources target key sourceDir)
    cpptools_runtime_copy(${target} resources_${key} "${sourceDir}" Resources)
endfunction()

# Every executable that links libclang::libclang needs libclang.dll next to it at runtime
# (a plain IMPORTED SHARED target doesn't do this automatically on Windows).
file(GLOB CPPCODETOOLS_CLANG_HEADERS "${CPPCODETOOLS_LLVM_ROOT}/lib/clang/*/include")
if(NOT EXISTS "${CPPCODETOOLS_CLANG_HEADERS}/stddef.h")
    message(FATAL_ERROR "clang's own headers (lib/clang/<version>/include) not found under CPPCODETOOLS_LLVM_ROOT='${CPPCODETOOLS_LLVM_ROOT}'")
endif()

function(cpptools_copy_libclang_dll target)
    cpptools_runtime_copy(${target} libclang "${CPPCODETOOLS_LIBCLANG_DLL}" "")
endfunction()

# Clang LibTooling - Dependency (cpptools_codegen)
# ==================================================
# See bluesky/cpp-codegen-plan.md - libclang (above) has no write API at all, so generating new
# C++ source (starting with delegate-wiring, DE-01/CCE-06) needs Clang's own C++ libraries (AST
# Matchers to find WHERE, a Fluent Builder + clang::format::reformat to build/format WHAT) linked
# in-process, not just the C ABI cpptools already uses. Same CPPCODETOOLS_LLVM_ROOT as libclang
# above (see its own comment) - resolved via Clang's own exported CMake package rather than
# hand-listing library names: ClangConfig.cmake's own CLANG_EXPORTED_TARGETS pulls in every
# transitively-required LLVM*.lib itself (~30-40 of them), which would be easy to get wrong by
# hand and silently break on a future LLVM version bump.
find_package(Clang CONFIG QUIET HINTS "${CPPCODETOOLS_LLVM_ROOT}" NO_DEFAULT_PATH)
if(NOT Clang_FOUND)
    message(FATAL_ERROR
        "Clang's CMake package (LibTooling/AST/ASTMatchers/Format) not found under "
        "CPPCODETOOLS_LLVM_ROOT='${CPPCODETOOLS_LLVM_ROOT}'. This needs a from-source LLVM build "
        "configured with -DLLVM_ENABLE_PROJECTS=clang;clang-tools-extra and cmake --install'd (the "
        "official llvm.org binary release doesn't ship these) - see bluesky/cpp-codegen-plan.md, "
        "or pass -DCPPCODETOOLS_LLVM_ROOT=<path> pointing at one.")
endif()

# find_package(Clang) above only knows one configuration's library paths - whichever
# CMAKE_BUILD_TYPE the CPPCODETOOLS_LLVM_ROOT tree itself was built+installed with (Release, a
# /MD build). This project's own build is a multi-config MSBuild tree though, and
# NativeEditControls/testharness build --config Debug (/MDd) - linking cpptools_codegen's
# Release-CRT Clang static libs into a Debug target is exactly the LNK2038 CRT mismatch recorded
# in bluesky/cpp-codegen-plan.md's "First slice" section. Rather than hand-listing the ~30-40
# transitively-pulled LLVM*/clang* imported targets a second time, patch an IMPORTED_LOCATION_DEBUG
# onto every already-declared imported target above whose name matches a .lib under a separate,
# Debug-configured (/MDd) install of the *same* LLVM version - CMake's imported-target config
# matching (case-insensitive) then picks the Debug path automatically for a --config Debug build
# and the Release path (set by find_package(Clang) above) for --config Release, same as any other
# multi-config imported target.
set(CPPCODETOOLS_LLVM_ROOT_DEBUG "${CPPCODETOOLS_DEPS_DIR}/LLVM-23.1.2_debug" CACHE PATH
    "Root of a Debug (/MDd) install of the same LLVM+Clang version as CPPCODETOOLS_LLVM_ROOT (built with -DCMAKE_BUILD_TYPE=Debug, then cmake --install'd) - patches in Debug-configuration library paths for cpptools_codegen's Clang imported targets so it can link into a --config Debug build. Leave unset/nonexistent to skip - cpptools_codegen will then only link in Release builds.")

if(EXISTS "${CPPCODETOOLS_LLVM_ROOT_DEBUG}")
    file(GLOB _cpptools_debug_clang_libs "${CPPCODETOOLS_LLVM_ROOT_DEBUG}/lib/*.lib")
    foreach(_cpptools_debug_lib ${_cpptools_debug_clang_libs})
        get_filename_component(_cpptools_debug_lib_target "${_cpptools_debug_lib}" NAME_WE)
        if(TARGET ${_cpptools_debug_lib_target})
            get_target_property(_cpptools_debug_lib_configs ${_cpptools_debug_lib_target} IMPORTED_CONFIGURATIONS)
            if(NOT _cpptools_debug_lib_configs)
                set(_cpptools_debug_lib_configs "")
            endif()
            if(NOT "DEBUG" IN_LIST _cpptools_debug_lib_configs)
                list(APPEND _cpptools_debug_lib_configs DEBUG)
                set_property(TARGET ${_cpptools_debug_lib_target} PROPERTY IMPORTED_CONFIGURATIONS ${_cpptools_debug_lib_configs})
            endif()
            set_property(TARGET ${_cpptools_debug_lib_target} PROPERTY IMPORTED_LOCATION_DEBUG "${_cpptools_debug_lib}")
        endif()
    endforeach()
    unset(_cpptools_debug_clang_libs)
    # Debug libraries need their own install's headers: assertions (on by default in a Debug LLVM) set
    # LLVM_ENABLE_ABI_BREAKING_CHECKS in abi-breaking.h, which changes class layouts (LNK2038 when they differ).
    set(CPPCODETOOLS_LLVM_INCLUDE_DIRS
        "$<IF:$<CONFIG:Debug>,${CPPCODETOOLS_LLVM_ROOT_DEBUG}/include,${CPPCODETOOLS_LLVM_ROOT}/include>")
else()
    set(CPPCODETOOLS_LLVM_INCLUDE_DIRS ${LLVM_INCLUDE_DIRS})
    message(STATUS
        "CPPCODETOOLS_LLVM_ROOT_DEBUG='${CPPCODETOOLS_LLVM_ROOT_DEBUG}' not found - cpptools_codegen "
        "will only link in Release builds (see its CMakeLists.txt comment above).")
endif()

# newui - Dependency
# ===================
# Pulled from git (the "main" branch of jimcrafton/newui - a branch cut specifically for
# this project to build against) rather than vendored as a static copy, unlike googletest below.
# EXCLUDE_FROM_ALL means declaring/populating it makes its targets (newui, newui_app, every
# examples/* and tools/reflectgen target) known to CMake without building any of them until
# something actually links against one - nothing does yet (no UI work in this repo so far), so
# this only adds the dependency, it doesn't change what actually gets built by default.

include(FetchContent)

# An existing checkout is used as it is. Otherwise a fresh build folder lets FetchContent's git step stash and pop it,
# which loses local work (an in-progress merge's MERGE_HEAD, for one). A clone without it is fetched as usual.
if(NOT FETCHCONTENT_SOURCE_DIR_NEWUI AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/newui/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_NEWUI "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/newui")
endif()

FetchContent_Declare(newui
    GIT_REPOSITORY https://github.com/jimcrafton/newui.git
    GIT_TAG main
    GIT_SHALLOW TRUE
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/newui
)

FetchContent_GetProperties(newui)
if(NOT newui_POPULATED)
    FetchContent_Populate(newui)
endif()

# newui's own CMakeLists.txt (add_subdirectory()'d below) hard-requires its reflectgen Python
# venv to already exist - a FATAL_ERROR from that project's cmake/ReflectGen.cmake otherwise,
# since it deliberately won't set one up itself (see that file's own comment). A fresh git fetch
# never includes it (.venv is gitignored in that repo), so bootstrap it here once, automatically,
# rather than requiring a manual step after every fresh clone of *this* repo. This does mean the
# first configure can hit the network (pip) - see README.md if you'd rather do this by hand and
# skip that.
set(NEWUI_REFLECTGEN_DIR "${newui_SOURCE_DIR}/tools/reflectgen")
set(NEWUI_REFLECTGEN_PYTHON "${NEWUI_REFLECTGEN_DIR}/.venv/Scripts/python.exe")

if(NOT EXISTS "${NEWUI_REFLECTGEN_PYTHON}")
    message(STATUS "newui reflectgen venv not found - bootstrapping at ${NEWUI_REFLECTGEN_DIR}/.venv")

    execute_process(
        COMMAND python -m venv .venv
        WORKING_DIRECTORY "${NEWUI_REFLECTGEN_DIR}"
        RESULT_VARIABLE NEWUI_REFLECTGEN_VENV_RESULT
    )
    if(NOT NEWUI_REFLECTGEN_VENV_RESULT EQUAL 0)
        message(FATAL_ERROR
            "newui reflectgen venv bootstrap failed: 'python -m venv .venv' exited with "
            "${NEWUI_REFLECTGEN_VENV_RESULT}. Run the steps in "
            "3rdparty/newui/tools/reflectgen/README.md's Setup section by hand instead.")
    endif()

    # Invoked as the venv's own python -m pip (not .venv/Scripts/pip.exe directly) - more
    # reliable than the pip.exe shim, which was observed once during development to silently
    # report success while installing into the wrong environment.
    execute_process(
        COMMAND "${NEWUI_REFLECTGEN_PYTHON}" -m pip install -r requirements.txt
        WORKING_DIRECTORY "${NEWUI_REFLECTGEN_DIR}"
        RESULT_VARIABLE NEWUI_REFLECTGEN_PIP_RESULT
    )
    if(NOT NEWUI_REFLECTGEN_PIP_RESULT EQUAL 0)
        message(FATAL_ERROR
            "newui reflectgen venv bootstrap failed: 'pip install -r requirements.txt' exited "
            "with ${NEWUI_REFLECTGEN_PIP_RESULT}.")
    endif()

    message(STATUS "newui reflectgen venv ready.")
endif()

add_subdirectory(${newui_SOURCE_DIR} ${newui_BINARY_DIR} EXCLUDE_FROM_ALL)

# classmodel - the class view's language-neutral model (docs/class-view-plan.md §2): types, the relationship rule
# table, Model. Standard library and lex (the rule table is JSON5) only; providers live with their language.
add_library(classmodel STATIC
    src/classmodel/model.cpp
    src/classmodel/rules.cpp
    src/classmodel/diagram.cpp
    src/classmodel/codeindex.cpp
    include/classmodel/codeindex.h
    include/classmodel/classmodel.h
    include/classmodel/diagram.h
    include/classmodel/rules.h)

target_include_directories(classmodel PUBLIC include)
target_link_libraries(classmodel PUBLIC lex)

add_library(cpptools STATIC
    src/parser.cpp
    src/semantictokens.cpp
    src/clangunit.cpp
    src/clangunit.h
    src/completionsession.cpp
    src/localfiles.cpp
    include/cpptools/localfiles.h
    src/quarantine.cpp
    include/cpptools/quarantine.h
    include/cpptools/completionsession.h
    src/classprovider.cpp
    include/cpptools/classprovider.h
    src/compileflags.cpp
    src/log.cpp
    src/delegatebindings.cpp
    src/projectindex.cpp
    src/includeanalysis.cpp
    src/classapi.cpp
    include/cpptools/classapi.h
    include/cpptools/delegatebindings.h
    include/cpptools/projectindex.h
    include/cpptools/includeanalysis.h
    include/cpptools/symbol.h
    include/cpptools/compileflags.h
    include/cpptools/diagnostic.h
    include/cpptools/parser.h
    include/cpptools/log.h)

target_include_directories(cpptools PUBLIC include ${CMAKE_CURRENT_BINARY_DIR}/include)
target_link_libraries(cpptools PUBLIC libclang::libclang classmodel paths)
add_dependencies(cpptools cpptools_version)

# cpptools_codegen - Clang LibTooling-based C++ source generation (bluesky/cpp-codegen-plan.md).
# Deliberately separate from cpptools (above), not folded into it - cpptools's own consumers
# (cppoutline, the existing NativeEditControls outline/diagnostics/rename/occurrence-highlighting
# code) only ever need the small, stable libclang C ABI; this pulls in Clang's much larger,
# non-ABI-stable C++ libraries (clangTooling/clangASTMatchers, see the Clang LibTooling dependency
# section above), which nothing else in this repo needs yet. First real slice, per the design
# doc's own "suggested first slice": classInsertionPoint() - given a class's current source, where
# does a new member go - proven with AST Matchers/getBraceRange() before any text-generation
# (Fluent Builder) work starts.
add_library(cpptools_codegen STATIC
    src/codegen/classinsertion.cpp
    src/codegen/classbody.cpp
    include/cpptools_codegen/classbody.h
    src/codegen/memberedits.cpp
    src/codegen/formatting.cpp
    include/cpptools_codegen/formatting.h
    include/cpptools_codegen/memberedits.h
    src/codegen/projectedits.cpp
    include/cpptools_codegen/projectedits.h
    src/codegen/accessmerge.cpp
    include/cpptools_codegen/classinsertion.h
    src/codegen/methodbuilder.cpp
    include/cpptools_codegen/methodbuilder.h
    src/codegen/classbuilder.cpp
    include/cpptools_codegen/classbuilder.h
    src/codegen/methodinsertion.cpp
    include/cpptools_codegen/methodinsertion.h
    src/codegen/delegatewiring.cpp
    include/cpptools_codegen/delegatewiring.h
    src/codegen/fieldinsertion.cpp
    include/cpptools_codegen/fieldinsertion.h
    src/codegen/controllerwiring.cpp
    include/cpptools_codegen/controllerwiring.h)

target_include_directories(cpptools_codegen PUBLIC include)
# LLVM's own exported CMake targets (ClangTargets.cmake) don't set INTERFACE_INCLUDE_DIRECTORIES/
# INTERFACE_COMPILE_DEFINITIONS on themselves at all (confirmed - a known LLVM CMake quirk, unlike
# a "modern" CMake package) - LLVM_INCLUDE_DIRS/LLVM_DEFINITIONS (set by LLVMConfig.cmake, pulled
# in transitively by find_package(Clang) above) are the documented way to add them by hand.
# PRIVATE: only classinsertion.cpp itself needs Clang's headers - the public
# cpptools_codegen/classinsertion.h above is deliberately Clang-opaque (plain std types only), so
# consumers of this library don't need them too.
target_include_directories(cpptools_codegen PRIVATE ${CPPCODETOOLS_LLVM_INCLUDE_DIRS})
target_compile_definitions(cpptools_codegen PRIVATE ${LLVM_DEFINITIONS})
target_link_libraries(cpptools_codegen PUBLIC clangTooling clangASTMatchers)

# cpptools_analysis - preprocessor and template analysis for the explorer's Analysis view (macro
# expansions, inactive #if regions, template instantiation lists), on Clang's own C++ libraries like
# cpptools_codegen above and with the same plain-std-types public headers, so consumers need no Clang headers.
add_library(cpptools_analysis STATIC
    src/analysis/macroanalysis.cpp
    src/analysis/templateanalysis.cpp
    src/analysis/coffobj.cpp
    src/analysis/analysistool.h
    include/cpptools_analysis/coffobj.h
    include/cpptools_analysis/macroanalysis.h
    include/cpptools_analysis/templateanalysis.h)

target_include_directories(cpptools_analysis PUBLIC include)
target_include_directories(cpptools_analysis PRIVATE ${CPPCODETOOLS_LLVM_INCLUDE_DIRS})
target_compile_definitions(cpptools_analysis PRIVATE ${LLVM_DEFINITIONS})
target_link_libraries(cpptools_analysis PUBLIC clangTooling)

# The Debug LLVM install has no PDBs beside its libs: hide the ~1000 LNK4099 warnings per exe/DLL that links them.
if(MSVC)
    target_link_options(cpptools_codegen INTERFACE /ignore:4099)
    target_link_options(cpptools_analysis INTERFACE /ignore:4099)
endif()

# lex - lossless lexing/parsing, semantic diff and syntax highlighting (JSON5 and C++ lexing),
# brought over from lexer-base. Standard library only, so the editors can highlight without
# pulling in libclang the way cpptools does.
add_library(lex STATIC
    src/lex/lexer_base.cpp
    src/lex/json5_lexer.cpp
    src/lex/json5_parser.cpp
    src/lex/json5_edit.cpp
    src/lex/utf8.cpp
    src/lex/json5_hash.cpp
    src/lex/json5_diff.cpp
    src/lex/json5_presentation.cpp
    src/lex/highlight.cpp
    src/lex/document_highlighter.cpp
    src/lex/json5_language.cpp
    src/lex/cpp_lexer.cpp
    src/lex/cpp_language.cpp
    src/lex/cpp_loops.cpp
    src/lex/bob_lexer.cpp
    src/lex/bob_language.cpp
    src/lex/bob_outline.cpp
    src/lex/cmake_lexer.cpp
    src/lex/cmake_parser.cpp
    src/lex/cmake_language.cpp
    src/lex/python_lexer.cpp
    src/lex/python_language.cpp
    include/lex/lex.h
    include/lex/lexer_base.h
    include/lex/json5_lexer.h
    include/lex/json5_ast.h
    include/lex/json5_parser.h
    include/lex/json5_edit.h
    include/lex/utf8.h
    include/lex/json5_hash.h
    include/lex/json5_diff.h
    include/lex/json5_presentation.h
    include/lex/highlight.h
    include/lex/json5_language.h
    include/lex/cpp_lexer.h
    include/lex/cpp_language.h
    include/lex/cpp_loops.h
    include/lex/bob_lexer.h
    include/lex/bob_language.h
    include/lex/bob_outline.h
    include/lex/cmake_lexer.h
    include/lex/cmake_parser.h
    include/lex/cmake_language.h
    include/lex/python_lexer.h
    include/lex/python_language.h)

target_include_directories(lex PUBLIC include)
if(MSVC)
    target_compile_options(lex PRIVATE /utf-8)
endif()

# paths - what a path really leads to (local drive, mapped drive, \\server share, device, URL), links followed by
# reading their targets, before anything opens it; dbgeng symbol paths too. std-only header (docs/ide-mcp-security.md §2).
add_library(paths STATIC
    src/paths/paths.cpp
    include/paths/paths.h)
target_include_directories(paths PUBLIC include)
if(MSVC)
    target_compile_options(paths PRIVATE /utf-8)
endif()

# mcp - Model Context Protocol server core (JSON-RPC over a ToolProvider) plus a named-pipe transport. Shared by
# cppdebug_mcp and the codetools IDE; codetools_mcp is the stdio bridge MCP clients start.
add_library(mcp STATIC
    src/mcp/json.cpp
    src/mcp/server.cpp
    src/mcp/pipe.cpp
    src/mcp/policy.cpp
    src/mcp/path_arguments.cpp
    include/mcp/json.h
    include/mcp/server.h
    include/mcp/pipe.h
    include/mcp/policy.h
    include/mcp/path_arguments.h)
target_include_directories(mcp PUBLIC include "${newui_SOURCE_DIR}/3rdparty/json5/include")
# The pipe's DACL and the server check (SIDs, tokens, SDDL); paths for the path-argument gate.
target_link_libraries(mcp PUBLIC advapi32 paths)
if(MSVC)
    target_compile_options(mcp PRIVATE /utf-8)
endif()

add_executable(codetools_mcp src/mcp/bridge_main.cpp)
target_link_libraries(codetools_mcp PRIVATE mcp)

# cppdebug - native debugger on Microsoft's debugger engine (dbgeng). Public headers are std-only;
# <windows.h>/<dbgeng.h> stay in the .cpp. See debugger-plan.md.
set(CPPDEBUG_DBGENG_DIR "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/Debuggers/x64" CACHE PATH
    "Debugging Tools for Windows x64 folder (dbgeng.dll and friends, copied next to debugger executables)")
add_library(cppdebug STATIC
    src/dbg/session.cpp
    src/dbg/dapsession.cpp
    src/dbg/dapreader.cpp
    include/dbg/dapsession.h
    src/dbg/switchsession.cpp
    include/dbg/switchsession.h
    include/dbg/dapreader.h
    include/dbg/dappipe.h
    src/dbg/bobruntime.cpp
    src/dbg/codeview.cpp
    src/dbg/service.cpp
    src/dbg/mcp_server.cpp
    include/dbg/types.h
    include/dbg/bobruntime.h
    include/dbg/codeview.h
    include/dbg/isession.h
    include/dbg/session.h
    include/dbg/service.h
    include/dbg/mcp_server.h)
# JSON is newui's vendored json5 (header-only); service.h exposes its types, hence PUBLIC.
target_include_directories(cppdebug PUBLIC include "${newui_SOURCE_DIR}/3rdparty/json5/include")
target_link_libraries(cppdebug PUBLIC dbgeng.lib mcp paths)
if(MSVC)
    target_compile_options(cppdebug PRIVATE /utf-8)
endif()

# cppdebug_mcp - stdio MCP server (headless session); registered in .mcp.json.
add_executable(cppdebug_mcp src/dbg/mcp_main.cpp)
target_link_libraries(cppdebug_mcp PRIVATE cppdebug)
if(MSVC)
    target_compile_options(cppdebug_mcp PRIVATE /utf-8)
endif()

# Every executable that hosts cppdebug needs the Kits copy of the engine next to it (System32's
# dbgeng.dll is older and lacks the modern data model).
function(cppdebug_copy_dbgeng target)
    foreach(dll dbgeng.dll dbghelp.dll dbgcore.dll dbgmodel.dll symsrv.dll)
        if(EXISTS "${CPPDEBUG_DBGENG_DIR}/${dll}")
            cpptools_runtime_copy(${target} ${dll} "${CPPDEBUG_DBGENG_DIR}/${dll}" "")
        else()
            message(WARNING "cppdebug: ${CPPDEBUG_DBGENG_DIR}/${dll} not found")
        endif()
    endforeach()
    # NatVis (std::string/vector rendering in dx): the engine looks in Visualizers\ next to the exe.
    if(EXISTS "${CPPDEBUG_DBGENG_DIR}/Visualizers")
        cpptools_runtime_copy(${target} visualizers "${CPPDEBUG_DBGENG_DIR}/Visualizers" Visualizers)
    endif()
endfunction()

cppdebug_copy_dbgeng(cppdebug_mcp)

# profile - what a running program costs: readings, points, history; and what a CPU recording says (docs/profiler-plan.md).
# Standard library only.
add_library(profile STATIC
    src/profile/aggregate.cpp
    src/profile/etlevents.cpp
    src/profile/profile.cpp
    src/profile/profilefile.cpp
    src/profile/report.cpp
    src/profile/trace.cpp
    include/profile/aggregate.h
    include/profile/etlevents.h
    include/profile/profile.h
    include/profile/report.h
    include/profile/symbols.h
    include/profile/trace.h
    src/profile/usagehistory.cpp
    src/profile/usagesampler.cpp
    include/profile/usage.h
    include/profile/usagehistory.h
    include/profile/usagesampler.h)
target_include_directories(profile PUBLIC include)
if(MSVC)
    target_compile_options(profile PRIVATE /utf-8)
endif()

# profile_read - reads a recording's file and PDBs. Not for the IDE's own process: DbgHelp is for one thread at a time, and its
# debugger uses it. The IDE starts codetools_profile.
add_library(profile_read STATIC
    src/profile/machine.cpp
    include/profile/machine.h
    src/profile/pdbfile.cpp
    src/profile/pdbsymbols.cpp
    src/profile/recording.cpp
    src/profile/unzip.cpp
    src/profile/unzip.h
    include/profile/pdbsymbols.h
    include/profile/recording.h)
target_link_libraries(profile_read PUBLIC profile PRIVATE zlib_static advapi32 dbghelp ole32)
if(MSVC)
    target_compile_options(profile_read PRIVATE /utf-8)
endif()

add_executable(codetools_profile src/profiletool/main.cpp)
target_link_libraries(codetools_profile PRIVATE profile_read)
if(MSVC)
    target_compile_options(codetools_profile PRIVATE /utf-8)
endif()

# codetools_collector records a running program for the IDE; profile_sampler is what it does it with, for the tests too.
add_library(profile_sampler STATIC
    src/collector/sampler.cpp
    src/collector/stackwalk.cpp
    src/collector/stackwalk.h
    include/profile/sampler.h)
target_link_libraries(profile_sampler PUBLIC profile PRIVATE winmm)
add_executable(codetools_collector src/collector/main.cpp)
target_link_libraries(codetools_collector PRIVATE profile_sampler profile_read)
if(MSVC)
    target_compile_options(profile_sampler PRIVATE /utf-8)
    target_compile_options(codetools_collector PRIVATE /utf-8)
endif()

# cppbuild - the IDE's builds: a backend per kind of project (CMake: presets, configure, the File API), the VS build
# environment, child processes in a job object, and the problems parsed from their output. std + Win32 + json5 only. See docs/ide-plan.md, I-3/I-4.
add_library(cppbuild STATIC
    src/build/text.cpp
    src/build/text.h
    src/build/lines.h
    src/build/presets.cpp
    src/build/diagnostics.cpp
    src/build/process.cpp
    src/build/processtree.cpp
    src/build/devenv.cpp
    src/build/directories.cpp
    src/build/backend.cpp
    src/build/cmakebackend.cpp
    src/build/bobproject.cpp
    src/build/bobbackend.cpp
    src/build/bobanalysis.cpp
    src/build/installer.cpp
    src/build/installerconfig.cpp
    src/build/bobjson.h
    src/build/bobserve.cpp
    src/build/session.cpp
    include/build/backend.h
    include/build/bobproject.h
    include/build/bobbackend.h
    include/build/bobanalysis.h
    include/build/bobserve.h
    include/build/cmakebackend.h
    include/build/presets.h
    include/build/diagnostics.h
    include/build/process.h
    include/build/processtree.h
    include/build/devenv.h
    include/build/installer.h
    include/build/installerconfig.h
    include/build/session.h
    )
target_include_directories(cppbuild PUBLIC include PRIVATE "${newui_SOURCE_DIR}/3rdparty/json5/include")
# cmakemodel reads the File API reply: the targets the build panel offers. lex: bob's units and imports (its outline).
# mcp: JSON helpers for `bobc --diagnostics=json`'s lines.
target_link_libraries(cppbuild PUBLIC cmakemodel PRIVATE lex mcp dbghelp)   # dbghelp: bob's crash dumps
# bob's front end, compiled in from a bob checkout (bob's docs/tooling.md). Without one the IDE builds with bob analysis off.
set(CPPCODETOOLS_BOB_ROOT "${CPPCODETOOLS_DEPS_DIR}/bob" CACHE PATH "A bob checkout: its tooling libraries for the IDE, and its programs and bobc for the tests")
if(EXISTS "${CPPCODETOOLS_BOB_ROOT}/src/tooling/CMakeLists.txt")
    set(BOB_TOOLING_ONLY ON)
    add_subdirectory("${CPPCODETOOLS_BOB_ROOT}" bob EXCLUDE_FROM_ALL)
    target_link_libraries(cppbuild PRIVATE bob::tooling)
    target_compile_definitions(cppbuild PRIVATE CPPCODETOOLS_HAS_BOB)
    # Tests make bob fault on purpose; not in a release.
    target_compile_definitions(cppbuild PUBLIC $<$<CONFIG:Debug>:CPPCODETOOLS_BOB_FAULT_HOOKS>)
else()
    message(STATUS "codetools: no bob checkout with src/tooling at CPPCODETOOLS_BOB_ROOT='${CPPCODETOOLS_BOB_ROOT}': bob analysis is off")
endif()
if(MSVC)
    target_compile_options(cppbuild PRIVATE /utf-8)
endif()
# winstaller.exe makes the installers (Build > Build Installer). This one is for the tests, goes beside a codetools.exe
# built here, and ships in its installer.
set(CPPCODETOOLS_WINSTALLER_ROOT "${CPPCODETOOLS_DEPS_DIR}/winstaller" CACHE PATH "A winstaller checkout with a built winstaller.exe")
set(CPPCODETOOLS_WINSTALLER "${CPPCODETOOLS_WINSTALLER_ROOT}/out/ninja/ninja-release/winstaller.exe")

# The bundled Python (cmake/python.cmake): the Claude panel's sidecar and the embedded interpreter.
option(CPPTOOLS_CLAUDE_PANEL "Bundle the Claude panel's Python sidecar with codetools" ON)
option(CPPTOOLS_SCRIPTING "Embed Python in codetools (the Python Console)" ON)
include(cmake/python.cmake)

# scripting - the embedded interpreter, the console engine and the `codetools` Python module (docs/feature-roadmap.md,
# feature 37). std + Win32 + pybind11; no newui, no ide/. Without CPPTOOLS_SCRIPTING its console only says it is not there.
if(CPPTOOLS_SCRIPTING)
    add_library(scripting STATIC
        src/scripting/pythonhome.cpp
        src/scripting/pythonruntime.cpp
        src/scripting/pythonruntime.h
        src/scripting/scriptconsole.cpp
        src/scripting/scriptcreate.cpp
        src/scripting/scriptdebugger.cpp
        src/scripting/scriptdesigner.cpp
        src/scripting/scriptevents.cpp
        src/scripting/scriptide.cpp
        src/scripting/scriptmodule.cpp
        src/scripting/scriptprofile.cpp
        src/scripting/scriptproject.cpp
        src/scripting/scriptusage.cpp
        src/scripting/scriptmoduleinternal.h
        include/scripting/idehosts.h
        include/scripting/scriptconsole.h
        include/scripting/scriptmodule.h)
    target_link_libraries(scripting PRIVATE cpptools_pybind11)
    add_dependencies(scripting claude_runtime)
else()
    add_library(scripting STATIC src/scripting/pythonhome.cpp src/scripting/scriptconsole_none.cpp include/scripting/scriptconsole.h)
endif()
target_include_directories(scripting PUBLIC include)
if(MSVC)
    target_compile_options(scripting PRIVATE /utf-8 /bigobj)
endif()

# claudepanel - the IDE's side of the Claude panel's sidecar: launch under a job object, the line protocol, and the
# billing state kept on the IDE's side. std + Win32 + json5. See docs/ide-claude-panel-plan.md.
add_library(claudepanel STATIC
    src/claudepanel/sidecar_host.cpp
    include/claudepanel/sidecar_host.h
    src/claudepanel/usage.cpp
    src/claudepanel/context.cpp
    src/claudepanel/approvals.cpp
    include/claudepanel/approvals.h
    src/claudepanel/message_log.cpp
    include/claudepanel/message_log.h
    src/claudepanel/tool_log.cpp
    include/claudepanel/tool_log.h
    src/claudepanel/text_diff.cpp
    include/claudepanel/text_diff.h
    src/claudepanel/problem_prompt.cpp
    src/claudepanel/context_chips.cpp
    include/claudepanel/context_chips.h
    src/claudepanel/at_completion.cpp
    src/claudepanel/conversation_store.cpp
    include/claudepanel/conversation_store.h
    include/claudepanel/at_completion.h
    include/claudepanel/problem_prompt.h
    include/claudepanel/context.h
    include/claudepanel/usage.h
    src/claudepanel/account_usage.cpp
    include/claudepanel/account_usage.h)
target_include_directories(claudepanel PUBLIC include)
target_link_libraries(claudepanel PUBLIC cppbuild mcp PRIVATE paths winhttp)
if(MSVC)
    target_compile_options(claudepanel PRIVATE /utf-8)
endif()

# git - the user's git.exe for the IDE: how it may be run for a folder that isn't trusted, and what it says (status, blame, log),
# line changes and patches. No views. See docs/feature-roadmap.md, 35.
add_library(git STATIC
    src/git/client.cpp
    src/git/status.cpp
    src/git/changes.cpp
    src/git/alignment.cpp
    src/git/words.h
    src/git/repository.cpp
    src/git/history.cpp
    src/git/conflicts.cpp
    src/git/merge.cpp
    src/git/sshkeys.cpp
    include/git/client.h
    include/git/status.h
    include/git/changes.h
    include/git/alignment.h
    include/git/repository.h
    include/git/history.h
    include/git/conflicts.h
    include/git/merge.h
    include/git/sshkeys.h)
target_include_directories(git PUBLIC include)
target_link_libraries(git PUBLIC cppbuild PRIVATE claudepanel paths)
if(MSVC)
    target_compile_options(git PRIVATE /utf-8)
endif()

# remote - the Linux and Mac hosts of docs/remote-host-plan.md: shell quoting, the ssh and WSL connections, the
# agent and the messages with it.
add_library(remote STATIC
    src/remote/shell.cpp
    src/remote/host.cpp
    src/remote/sha256.cpp
    src/remote/link.cpp
    src/remote/agent.cpp
    src/remote/work.cpp
    src/remote/push.cpp
    src/remote/folder.cpp
    src/remote/copy.cpp
    src/remote/savegate.cpp
    src/remote/git.cpp
    include/remote/copy.h
    include/remote/savegate.h
    include/remote/git.h
    include/remote/folder.h
    src/remote/elf.cpp
    src/remote/process.cpp
    src/remote/debugpipe.cpp
    src/remote/terminal.cpp
    include/remote/terminal.h
    src/remote/cores.cpp
    include/remote/cores.h
    src/remote/debuggers.cpp
    include/remote/debuggers.h
    include/remote/debugpipe.h
    src/remote/headers.cpp
    src/remote/hostfiles.cpp
    src/remote/hostfiles.h
    include/remote/headers.h
    src/remote/cmakebackend.cpp
    include/remote/cmakebackend.h
    include/remote/process.h
    include/remote/work.h
    include/remote/push.h
    include/remote/elf.h
    include/remote/shell.h
    include/remote/host.h
    include/remote/sha256.h
    include/remote/link.h
    include/remote/agent.h)
target_include_directories(remote PUBLIC include)
target_link_libraries(remote PUBLIC cppbuild cppdebug mcp PRIVATE git paths cmakemodel)
if(MSVC)
    target_compile_options(remote PRIVATE /utf-8)
endif()

include(cmake/agent.cmake)   # the program `remote` starts on a host

# Started by git and ssh to ask the user for a password (ide/Askpass).
add_executable(codetools_askpass src/git/askpass_main.cpp)
target_link_libraries(codetools_askpass PRIVATE mcp)

# claudeview - the Claude panel's conversation as styled text (markdown via newui, code via lex); no views.
add_library(claudeview STATIC
    src/claudepanel/conversation.cpp
    include/claudepanel/conversation.h)
target_include_directories(claudeview PUBLIC include)
target_link_libraries(claudeview PUBLIC claudepanel newui lex mcp)

# cmakemodel - the project as CMake's File API describes it (targets, sources, link edges, and the
# CMakeLists line behind each). No CMake or Clang dependency: lex's JSON parser only. See
# solution-explorer-plan.md, Phase 1.
add_library(cmakemodel STATIC
    src/cmakemodel/model.cpp
    src/cmakemodel/fileapi.cpp
    src/cmakemodel/objectfiles.cpp
    src/cmakemodel/editor.cpp
    src/cmakemodel/newtarget.cpp
    include/cmakemodel/editor.h
    include/cmakemodel/newtarget.h
    include/cmakemodel/model.h
    include/cmakemodel/objectfiles.h
    include/cmakemodel/fileapi.h)
target_include_directories(cmakemodel PUBLIC include)
target_link_libraries(cmakemodel PUBLIC lex)
if(MSVC)
    target_compile_options(cmakemodel PRIVATE /utf-8)
endif()

add_subdirectory(tools/cppoutline)

# codetools++ VSIX support - extension/NativeEditControls.dll, the native HWND edit surface
# CodeToolsVsix.csproj (the VSIX/C# package - extension/CodeToolsVsix/) P/Invokes into. A normal
# CMake SHARED library target, not a hand-written vcxproj - target_link_libraries(... PRIVATE
# cpptools newui) below gets every one of cpptools'/newui's own PUBLIC include dirs and link
# libraries (libclang, blend2d, Comctl32/Uxtheme/Ole32/..., see newui's own top-level
# CMakeLists.txt) transitively, with nothing to hand-maintain here. There is no separate C
# API/bridge library - it calls cpptools::Parser and hosts a real newui::RootView both in-process
# (see CppEditorControl.cpp/EditThreadHost.cpp). CodeToolsVsix.csproj's own build invokes
# `cmake --build --target NativeEditControls` against this build tree before deploying the result
# alongside itself - nothing needs to be add_subdirectory()'d here for that.
# nativeeditcontrols_core - every NativeEditControls source shared by the DLL, testharness and
# nativeeditcontrols_tests, compiled once. An OBJECT library (not STATIC) so no translation unit
# is dropped by the linker for lack of a reference (static registrations).
add_library(nativeeditcontrols_core OBJECT
    extension/NativeEditControls/NativeEditor.cpp
    extension/NativeEditControls/CppEditor.cpp
    extension/NativeEditControls/CompletionController.cpp
    extension/NativeEditControls/CompletionUnit.cpp
    extension/NativeEditControls/CallSite.cpp
    extension/NativeEditControls/EditorAppearance.cpp
    extension/NativeEditControls/DesignerEditor.cpp
    extension/NativeEditControls/DesignerView.cpp
    extension/NativeEditControls/DetachedItemKeeper.cpp
    extension/NativeEditControls/PropertyEditor.cpp
    extension/NativeEditControls/CalloutPlacement.cpp
    extension/NativeEditControls/ViewStyleRegistry.cpp
    extension/NativeEditControls/GradientEditorDialog.cpp
    extension/NativeEditControls/ColorPicker.cpp
    extension/NativeEditControls/ColorEditorDialog.cpp
    extension/NativeEditControls/PaintUtils.cpp
    extension/NativeEditControls/ColorChoices.cpp
    extension/NativeEditControls/ComponentEditor.cpp
    extension/NativeEditControls/MenuDesigner.cpp
    extension/NativeEditControls/SourceView.cpp
    extension/NativeEditControls/HighlightController.cpp
    extension/NativeEditControls/IncludeManager.cpp
    extension/NativeEditControls/IncludePlanner.cpp
    extension/NativeEditControls/NewControllerDialog.cpp
    extension/NativeEditControls/GridTracksEditorDialog.cpp
    extension/NativeEditControls/ControllerRef.cpp
    extension/NativeEditControls/ControllerWiringAction.cpp
    extension/NativeEditControls/ControllerBindings.cpp
    extension/NativeEditControls/DelegateChips.cpp
    extension/NativeEditControls/WiringRequestBuilder.cpp
    extension/NativeEditControls/CodegenEditAdapter.cpp
    extension/NativeEditControls/HostEditorBridge.cpp
    extension/NativeEditControls/HostLocationOpener.cpp
    extension/NativeEditControls/DocumentEditService.cpp
    extension/NativeEditControls/CMakeEditService.cpp
    extension/NativeEditControls/FindEngine.cpp
    extension/NativeEditControls/FindReplaceController.cpp
    extension/NativeEditControls/MinimapStrip.cpp
    extension/NativeEditControls/CppHighlight.cpp
    extension/NativeEditControls/HighlightDocument.cpp
    extension/NativeEditControls/EditorTyping.cpp
    extension/NativeEditControls/CppDiagnostics.cpp
    extension/NativeEditControls/CodeFormat.cpp
    extension/NativeEditControls/DesignerClipboard.cpp
    extension/NativeEditControls/DesignerScript.cpp
    extension/NativeEditControls/DesignerArrange.cpp
    extension/NativeEditControls/ToolboxRegistry.cpp
    extension/NativeEditControls/Toolbox.cpp
    extension/NativeEditControls/Workspace.cpp
    extension/NativeEditControls/CanvasWell.cpp
    extension/NativeEditControls/ComponentTray.cpp
    extension/NativeEditControls/DocumentSettings.cpp
    extension/NativeEditControls/ViewDesignerController.cpp
    extension/NativeEditControls/ViewDesignerModel.cpp
    extension/NativeEditControls/PropertiesModel.cpp
    extension/NativeEditControls/PropertyItem.cpp
    extension/NativeEditControls/PropertiesGrid.cpp
    extension/NativeEditControls/HoverTooltip.cpp
    extension/NativeEditControls/IssuesPopup.cpp
    extension/NativeEditControls/IncludeGraphLayout.cpp
    extension/NativeEditControls/IncludeGraphPopup.cpp
    extension/NativeEditControls/FontCatalog.cpp
    extension/NativeEditControls/FontsModel.cpp
    extension/NativeEditControls/FontsSurface.cpp
    extension/NativeEditControls/DesignerSurface.cpp
    extension/NativeEditControls/IssuePeek.cpp
    extension/NativeEditControls/ProblemList.cpp
    extension/NativeEditControls/EditorNotice.cpp
    extension/NativeEditControls/EditorStatusBar.cpp
    extension/NativeEditControls/DocumentTabs.cpp
    extension/NativeEditControls/DebugController.cpp
    extension/NativeEditControls/DebugPanels.cpp
    extension/NativeEditControls/DebugDialogs.cpp
    extension/NativeEditControls/PropertiesPanel.cpp
    extension/NativeEditControls/DocumentOutline.cpp
    extension/NativeEditControls/SelectionOverlay.cpp
    extension/NativeEditControls/LayoutEditingPolicy.cpp
    extension/NativeEditControls/DirectoryTree.cpp
    extension/NativeEditControls/TextEncoding.cpp
    extension/NativeEditControls/Settings.cpp
    extension/NativeEditControls/SettingsFile.cpp
    extension/NativeEditControls/ExplorerModel.cpp
    extension/NativeEditControls/ExplorerClasses.cpp
    extension/NativeEditControls/ClassDiagramModel.cpp
    extension/NativeEditControls/ClassDiagramCanvas.cpp
    extension/NativeEditControls/ClassDiagramView.cpp
    extension/NativeEditControls/ClassEdits.cpp
    extension/NativeEditControls/CppClassEditBackend.cpp
    extension/NativeEditControls/CppSymbolQueries.cpp
    extension/NativeEditControls/HeaderSource.cpp
    extension/NativeEditControls/SymbolQueries.cpp
    extension/NativeEditControls/MemberEditMenu.cpp
    extension/NativeEditControls/ClassTools.cpp
    extension/NativeEditControls/ChangeSignatureDialog.cpp
    extension/NativeEditControls/InlineEditField.cpp
    extension/NativeEditControls/HiddenBuffer.cpp
    extension/NativeEditControls/ClassDiagramEditor.cpp
    extension/NativeEditControls/HeaderFlags.cpp
    extension/NativeEditControls/ExplorerItem.cpp
    extension/NativeEditControls/ExplorerAnalysis.cpp
    extension/NativeEditControls/ObjectLookup.cpp
    extension/NativeEditControls/WorkspaceInfo.cpp
    extension/NativeEditControls/NativeToolWindow.cpp
    extension/NativeEditControls/ProjectExplorer.cpp
    extension/NativeEditControls/ProjectModel.cpp
    extension/NativeEditControls/ExplorerToolWindow.cpp
    extension/NativeEditControls/Logging.cpp)
# These have outgrown the default object-file section limit (C1128), as newui's controls.cpp did.
if(MSVC)
    set_source_files_properties(
        extension/NativeEditControls/DesignerView.cpp
        extension/NativeEditControls/ProjectExplorer.cpp
        PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()

target_compile_definitions(nativeeditcontrols_core PUBLIC
    WIN32_LEAN_AND_MEAN
    NOMINMAX   # headers here include Windows.h themselves
    UNICODE
    _UNICODE
)

set(VSEXT_INCLUDES "C:/Program Files/Microsoft Visual Studio/18/Community/VSSDK/VisualStudioIntegration/Common/Inc")
target_include_directories(nativeeditcontrols_core PUBLIC include ${VSEXT_INCLUDES})
target_link_libraries(nativeeditcontrols_core PUBLIC cpptools cpptools_codegen cpptools_analysis cmakemodel newui lex cppdebug mcp user32.lib gdi32.lib comdlg32.lib)
add_dependencies(nativeeditcontrols_core cpptools_version)

# newui ownership rules (CLAUDE.md, "UI classes are views"): fails the build on a new finding.
set(CPPTOOLS_VIEW_CHECK_STAMP ${CMAKE_CURRENT_BINARY_DIR}/checkViewOwnership.stamp)
file(GLOB_RECURSE CPPTOOLS_VIEW_CHECK_FILES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls/*.h ${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ide/*.h ${CMAKE_CURRENT_SOURCE_DIR}/ide/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)
add_custom_command(OUTPUT ${CPPTOOLS_VIEW_CHECK_STAMP}
    COMMAND ${NEWUI_REFLECTGEN_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/tools/checkViewOwnership.py
            --root ${CMAKE_CURRENT_SOURCE_DIR} --stamp ${CPPTOOLS_VIEW_CHECK_STAMP}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/checkViewOwnership.py ${CPPTOOLS_VIEW_CHECK_FILES}
    COMMENT "Checking newui ownership rules (tools/checkViewOwnership.py)"
    VERBATIM)
add_custom_target(checkViewOwnership DEPENDS ${CPPTOOLS_VIEW_CHECK_STAMP})
add_dependencies(nativeeditcontrols_core checkViewOwnership)

add_library(NativeEditControls SHARED
    extension/NativeEditControls/NativeEditControlApi.h
    extension/NativeEditControls/NativeEditControlApi.cpp
    extension/NativeEditControls/dllmain.cpp
    extension/NativeEditControls/VsAutomation.cpp
    extension/NativeEditControls/NativeEditControl.rc
    )

target_compile_definitions(NativeEditControls PRIVATE NATIVEEDITCONTROL_EXPORTS)

target_link_libraries(NativeEditControls PRIVATE nativeeditcontrols_core)

# GUI tests inside VS: the DLL links newui's automation server and listens on the pipe named by the
# CodeTools.automation.pipe option. OFF for anything that ships; turn it on only to run guitest's VS tests.
option(CPPTOOLS_VS_AUTOMATION "Build NativeEditControls.dll with newui's automation server (test builds only)" OFF)
if(CPPTOOLS_VS_AUTOMATION)
    target_link_libraries(NativeEditControls PRIVATE newui_automation)
    target_compile_definitions(NativeEditControls PRIVATE CPPTOOLS_VS_AUTOMATION)
endif()

# testharness - a plain newui::Application/newui::Frame .exe (extension/NativeEditControls/
# testharness/testharness.cpp) for exercising NativeEditControls' editing code directly, without
# going through VS/the managed VSIX layer at all. Compiles NativeEditor.cpp/CppEditor.cpp/
# DesignerEditor.cpp/TextEncoding.cpp/Logging.cpp directly into this .exe rather than linking
# NativeEditControls.dll - NativeEditor/NativeEditManager/CppEditor/DesignerEditor are plain
# classes, never __declspec(dllexport)'d (only the extern "C" functions in
# NativeEditControlApi.cpp are), so the DLL's import library wouldn't expose them for this
# harness to call directly the way it does (createEditor(newui::RootView*, ...), editor->load()/
# save()) - see NativeEditor.h's own comment on that overload.
add_executable(testharness extension/NativeEditControls/testharness/testharness.cpp)
target_link_libraries(testharness PRIVATE nativeeditcontrols_core)

# GUI automation (newui's opt-in newui_automation): lets a test driver find views and read state
# over a pipe when the exe is started with --automation <pipe>. Only the testharness has it; the
# DLL never links it.
option(CPPTOOLS_GUI_AUTOMATION "Build the testharness with newui's automation server" ON)
if(CPPTOOLS_GUI_AUTOMATION)
    target_link_libraries(testharness PRIVATE newui_automation)
    target_compile_definitions(testharness PRIVATE CPPTOOLS_GUI_AUTOMATION)
endif()

cpptools_copy_libclang_dll(NativeEditControls)
cpptools_copy_libclang_dll(testharness)
cppdebug_copy_dbgeng(testharness)

# Icon/image resources (extension/NativeEditControls/Resources/Images/...) - pulled from the
# bluesky/ mockups, resolved at runtime via newui::Bundle::loadImage()/resourcesDir()
# (<exe dir>/Resources).
cpptools_copy_resources(NativeEditControls editor "${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls/Resources")
cpptools_copy_resources(testharness editor "${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls/Resources")

# codetools - the IDE shell (docs/ide-plan.md). Its window is ide/Resources/codetools.newui; the editors,
# explorer and debugger come from nativeeditcontrols_core.
add_executable(codetools
    ide/main.cpp
    ide/AddTargetController.cpp
    ide/BobProjectModel.cpp
    ide/CMakeProjectModel.cpp
    ide/BobClassEditBackend.cpp
    ide/BobClasses.cpp
    ide/BobClassesController.cpp
    ide/BobLanguageController.cpp
    ide/BobService.cpp
    ide/BobSymbols.cpp
    ide/CppLanguageController.cpp
    ide/FontsColorsModel.cpp
    ide/FontsColorsPage.cpp
    ide/FormatController.cpp
    ide/LanguageCommandsController.cpp
    ide/LanguageController.cpp
    ide/DesignerCommandsController.cpp
    ide/BuildController.cpp
    ide/ClassEditReviewDialog.cpp
    ide/ClaudeController.cpp
    ide/ClaudePanel.cpp
    ide/ClaudeLogView.cpp
    ide/CommandsController.cpp
    ide/DebuggerController.cpp
    ide/DocumentsController.cpp
    ide/ExplorerController.cpp
    ide/IdeWindowController.cpp
    ide/McpController.cpp
    ide/McpCMakeTools.cpp
    ide/McpCreateTools.cpp
    ide/McpDesignerTools.cpp
    ide/McpClassTools.cpp
    ide/McpScriptTools.cpp
    ide/McpSymbolTools.cpp
    ide/McpTerminalTools.cpp
    ide/McpPolicy.cpp
    ide/McpTools.cpp
    ide/LaunchSettingsDialog.cpp
    ide/InstallerSettingsDialog.cpp
    ide/NewFile.cpp
    ide/NewFileController.cpp
    ide/NewFileDialog.cpp
    ide/NewProjectController.cpp
    ide/NewProjectDialog.cpp
    ide/OptionsCatalog.cpp
    ide/OptionsDialog.cpp
    ide/OutputController.cpp
    ide/Askpass.cpp
    ide/remote/HostsController.cpp
    ide/remote/HostConflictController.cpp
    ide/remote/HostFolderController.cpp
    ide/remote/HostWorkController.cpp
    ide/profile/CallBands.cpp
    ide/profile/CodeMapCanvas.cpp
    ide/profile/FlameCanvas.cpp
    ide/profile/ProfileBuildDialog.cpp
    ide/profile/ProfileCode.cpp
    ide/profile/ProfileCodeController.cpp
    ide/profile/ProfileController.cpp
    ide/profile/ProfileHeat.cpp
    ide/profile/ProfileHeatController.cpp
    ide/profile/ProfileLayout.cpp
    ide/profile/ProfileModel.cpp
    ide/profile/ProfilePaint.cpp
    ide/profile/ProfileRecorder.cpp
    ide/profile/ProfileReport.cpp
    ide/profile/ProfileSource.cpp
    ide/profile/ProfileStore.cpp
    ide/profile/ProfileTimeline.cpp
    ide/profile/ProfileView.cpp
    ide/profile/ProfilingBuild.cpp
    ide/remote/HostTerminalSource.cpp
    ide/remote/HostTerminalSource.h
    ide/profile/ProgramUsageController.cpp
    ide/profile/ProgramUsageModel.cpp
    ide/profile/ProgramUsagePanel.cpp
    ide/profile/UsageGraph.cpp
    ide/profile/UsageText.cpp
    ide/profile/OutputMarks.cpp
    ide/profile/UsageReport.cpp
    ide/ProjectCreator.cpp
    ide/ProjectTemplates.cpp
    ide/FileSearch.cpp
    ide/FindInFilesBar.cpp
    ide/FindInFilesController.cpp
    ide/FuzzyMatcher.cpp
    ide/GoToController.cpp
    ide/QuickPickController.cpp
    ide/QuickPickModel.cpp
    ide/QuickPickView.cpp
    ide/ReferencesController.cpp
    ide/ReferencesModel.cpp
    ide/ReferencesPanel.cpp
    ide/RunController.cpp
    ide/RunTarget.cpp
    ide/git/BranchController.cpp
    ide/git/ChangePeek.cpp
    ide/git/ChangesController.cpp
    ide/git/ChangesPanel.cpp
    ide/git/ConflictBar.cpp
    ide/git/ConflictController.cpp
    ide/git/DiffText.cpp
    ide/git/Declarations.cpp
    ide/git/DiffView.cpp
    ide/git/HistoryController.cpp
    ide/git/MergeController.cpp
    ide/git/MergeFile.cpp
    ide/git/MergeResultModel.cpp
    ide/git/MergeView.cpp
    ide/git/HistoryModel.cpp
    ide/git/HistoryView.cpp
    ide/git/GitController.cpp
    ide/git/GitDiffController.cpp
    ide/git/GitEditorController.cpp
    ide/git/GitModel.cpp
    ide/git/GitPanel.cpp
    ide/git/RepositoryController.cpp
    ide/git/RepositoryModel.cpp
    ide/git/RepositoryView.cpp
    ide/git/SshKeyController.cpp
    ide/git/SshKeyDialog.cpp
    ide/hosts/BuildHostController.cpp
    ide/hosts/ClassHostController.cpp
    ide/hosts/CreateHostController.cpp
    ide/hosts/DebuggerHostController.cpp
    ide/hosts/DesignerHostController.cpp
    ide/hosts/DocumentHostController.cpp
    ide/hosts/DocumentLookup.cpp
    ide/hosts/ShellHostsController.cpp
    ide/hosts/GitHostController.cpp
    ide/hosts/ProfileHostController.cpp
    ide/hosts/SymbolHostController.cpp
    ide/hosts/TerminalHostController.cpp
    ide/hosts/TextEdits.cpp
    ide/scripting/PythonConsolePanel.cpp
    ide/scripting/ScriptConsoleModel.cpp
    ide/scripting/ScriptHandlersView.cpp
    ide/scripting/ScriptScope.cpp
    ide/scripting/ScriptingController.cpp
    ide/Session.cpp
    ide/StateFile.cpp
    ide/ToolbarTray.cpp
    ide/ToolbarsController.cpp
    ide/terminal/CommandMatch.cpp
    ide/terminal/CommandQuestion.cpp
    ide/terminal/CommandRun.cpp
    ide/terminal/FolderWatch.cpp
    ide/terminal/PtySession.cpp
    ide/terminal/Shell.cpp
    ide/terminal/TerminalController.cpp
    ide/terminal/TerminalGrid.cpp
    ide/terminal/TerminalFindBar.cpp
    ide/terminal/TerminalKeys.cpp
    ide/terminal/TerminalLinks.cpp
    ide/terminal/TerminalModel.cpp
    ide/terminal/TerminalSource.h
    ide/terminal/TerminalPainter.cpp
    ide/terminal/TerminalPalette.cpp
    ide/terminal/TerminalPanel.cpp
    ide/terminal/TerminalProfiles.cpp
    ide/terminal/TerminalSearch.cpp
    ide/terminal/TerminalSelection.cpp
    ide/terminal/TerminalTabStrip.cpp
    ide/terminal/TerminalView.cpp
    ide/terminal/Unicode.cpp
    ide/terminal/VtParser.cpp
    ide/Workspace.cpp
    ide/WorkspaceController.cpp)
target_include_directories(codetools PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls")
target_link_libraries(codetools PRIVATE nativeeditcontrols_core mcp cppbuild claudepanel claudeview scripting git remote profile bcrypt)
target_compile_definitions(codetools PRIVATE CPPTOOLS_PYTHON_DEV_HOME="${CPPTOOLS_PYTHON_HOME}")
# The bridge MCP clients start lives next to the IDE it launches.
add_dependencies(codetools codetools_mcp codetools_askpass codetools_profile codetools_collector)
if(TARGET codetools_agent)
    add_dependencies(codetools codetools_agent)
    get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(multi_config)   # the exe is in a folder of its own: the hosts' programs go beside it
        add_custom_command(TARGET codetools POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:codetools>/agents
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CODETOOLS_AGENT_PROGRAMS} $<TARGET_FILE_DIR:codetools>/agents)
    endif()
endif()
if(CPPTOOLS_GUI_AUTOMATION)
    target_link_libraries(codetools PRIVATE newui_automation)
    target_compile_definitions(codetools PRIVATE CPPTOOLS_GUI_AUTOMATION)
endif()
cpptools_copy_libclang_dll(codetools)
# clang's own headers (stddef.h, the intrinsics), for code that is built on a host: libclang can't read gcc's.
cpptools_runtime_copy(codetools clang_headers "${CPPCODETOOLS_CLANG_HEADERS}" clang/include)
cppdebug_copy_dbgeng(codetools)
cpptools_copy_resources(codetools editor "${CMAKE_CURRENT_SOURCE_DIR}/extension/NativeEditControls/Resources")
cpptools_copy_resources(codetools ide "${CMAKE_CURRENT_SOURCE_DIR}/ide/Resources")
# newui's own dialogs (Resources/*.newui there).
cpptools_runtime_copy(codetools newui_textinputdialog "${newui_SOURCE_DIR}/Resources/textinputdialog.newui" Resources FILE)

# The Claude panel's sidecar (docs/ide-claude-panel-plan.md) and the Python Console both use the bundled Python.
if(CPPTOOLS_CLAUDE_PANEL OR CPPTOOLS_SCRIPTING)
    cpptools_copy_python_home(codetools)
endif()
cpptools_copy_python_dlls(codetools)
if(CPPTOOLS_CLAUDE_PANEL)
    cpptools_runtime_copy(codetools claude_panel_py "${CMAKE_CURRENT_SOURCE_DIR}/tools/claude_panel/claude_panel.py" claude FILE)
endif()
# A windowed program in Release, so that no console opens behind the installed IDE; main() stays the entry point. Other
# builds keep the console.
set_target_properties(codetools PROPERTIES WIN32_EXECUTABLE $<CONFIG:Release>)
if(MSVC)
    target_link_options(codetools PRIVATE $<$<CONFIG:Release>:/ENTRY:mainCRTStartup>)
endif()

if(EXISTS "${CPPCODETOOLS_WINSTALLER}")
    cpptools_runtime_copy(codetools winstaller "${CPPCODETOOLS_WINSTALLER}" "")
endif()

# What the installer ships.
include(cmake/install.cmake)

# GoogleTest - Testing Framework
# ==============================
# Vendored under 3rdparty/ as a permanent part of the project (copied from newui's own vendored
# copy, release v1.17.0) - same setup as newui's own top-level CMakeLists.txt. Guarded by
# `if(NOT TARGET gtest_main)` because newui's own CMakeLists.txt (pulled in above via
# FetchContent) vendors and add_subdirectory()s its own copy of googletest too - EXCLUDE_FROM_ALL
# on the newui directory keeps its targets out of the default build, but doesn't stop CMake from
# *defining* them at configure time, so without this guard the two copies collide on the same
# target names (CMP0002). Whichever copy configures first wins; either is fine since both are the
# same googletest release.

# Tests and benchmarks; OFF for the preset "Installer", which builds what ships.
option(CPPTOOLS_TESTS "Build the tests and benchmarks" ON)
if(NOT CPPTOOLS_TESTS)
    return()
endif()

if(NOT TARGET gtest_main)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

    add_subdirectory(3rdparty/googletest)
endif()

enable_testing()
add_subdirectory(unittests)

# GUI tests need the testharness built with its automation server.
if(CPPTOOLS_GUI_AUTOMATION)
    add_subdirectory(guitest)
endif()

# Benchmarks (docs/benchmarks.md); after guitest, whose driver the GUI benchmark uses.
add_subdirectory(bench)
