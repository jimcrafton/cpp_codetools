# Libraries

All are static libraries declared in the root `CMakeLists.txt`, with public headers in `include/<name>/` and sources in `src/<name>/`
unless noted. Keep dependencies pointing the way the table shows: a library that needs no UI should stay testable without one.

| Library | Purpose | Depends on | Tests |
|---|---|---|---|
| `lex` | Lexers, highlighting, JSON5 parse/diff/edit, CMake parse, bob outline | Standard library only | `lex_tests` |
| `paths` | What a path really leads to, before anything opens it | Win32 | `paths_tests` |
| `classmodel` | Language-neutral classes, relations, diagrams, `CodeIndex` | `lex` | `classmodel_tests` |
| `cmakemodel` | Reads the CMake File API; plans edits to CMake files | `lex` | `cmakemodel_tests` |
| `cpptools` | libclang: parse, sessions, completion, project index, compile flags | libclang, `classmodel`, `paths` | `cpptools_tests` |
| `cpptools_codegen` | Plans C++ source edits; clang-format | Clang LibTooling, AST matchers | `cpptools_codegen_tests` |
| `cpptools_analysis` | Macros, templates, COFF code size | Clang LibTooling | `cpptools_analysis_tests` |
| `mcp` | JSON-RPC/MCP server, named pipe, policy levels, JSON helpers | `paths`, newui's json5 headers | `cppdebug_tests` |
| `cppdebug` (`dbg/`) | Debugger over dbgeng, the one over DAP, and the MCP commands | dbgeng, `mcp`, `paths` | `cppdebug_tests` |
| `cppbuild` (`build/`) | Build backends, processes, diagnostics, installers | `cmakemodel`, `lex`, `mcp`, bob's front end (optional) | `cppbuild_tests` |
| `profile` | What a running program costs: readings into points, and their history. What a CPU recording says: its events joined into samples with stacks (`Trace`), one program's part of it with names and lines (`Profile`, the `.ctprofile` file), and where its time went for a part of it (`aggregate.h`: functions, call tree, callers and callees, threads over time, and `samplesOf` for any group of code places; a `CallTree` is made once, a `Selection` only counts again), which every view and report takes its numbers from | none (std only) | `profile_tests` |
| `profile_sampler` | Records a running x64 program: stops each busy thread for microseconds, copies its stack and reads the copy (`src/collector`), for `codetools_collector` | `profile` | `profile_read_tests` |
| `profile_read` | Reads a recording's file (`.etl`, `.diagsession`) and PDBs, for `codetools_profile` and `codetools_collector` | `profile`, zlib (newui's), DbgHelp | `profile_read_tests` |
| `remote` | Hosts over ssh and WSL, the agent's messages, push, builds, programs and debuggers on a host (`src/agent` is the other end) | `cppbuild`, `mcp`, `git`, `paths`, `cmakemodel` | `remote_tests`; `agent_tests` on Linux |
| `git` | Runs `git.exe` and reads its formats; line alignment, merges | `cppbuild`, `claudepanel`, `paths` | `git_tests` |
| `claudepanel` | The Claude panel without its views: sidecar, approvals, usage, storage | `cppbuild`, `mcp`, `paths` | `claudepanel_tests` |
| `claudeview` | How a conversation is drawn | `claudepanel`, newui, `lex` | `claudepanel_tests` |
| `scripting` | Embedded Python, the `codetools` module, the host interfaces | pybind11, the bundled CPython | `scripting_tests` |

`src/*.cpp` directly under `src/` is `cpptools`.

## lex

`LexerBase` is the shared base of the lexers for C++, bob, CMake, Python and JSON5. A `Language` bundles what highlighting needs.
`SyntaxHighlighter` and `DocumentHighlighter` give style ranges and folds; `Theme` gives the built-in colors.

Two parsers keep exact source ranges, which is what lets the IDE change one value and leave the rest of a file as the user wrote it:

- `lex::json5`: a lossless parser, a structural diff, and `setValue` / `removeValue` (`json5_edit.h`). The settings file and
  `installer.json5` are edited this way, comments kept.
- `lex::cpp::loopsIn`: the loops of a C++ text with their lines and depth, from its tokens (`cpp_loops.h`).
- `lex::cmake::parse`: every command and argument with its range, tolerant of half-written files. `cmakemodel` edits on top of it.

## cpptools

The C++ knowledge of the IDE, on libclang's C API. `clang-c` headers stay inside the `.cpp` files.

| Type | Use |
|---|---|
| `Parser` | A one-off parse to a symbol tree and diagnostics; what `cppoutline` uses |
| `Session` | A translation unit kept open for one file. Reparses reuse the precompiled preamble. Answers outline, hover, definitions, symbol at a place, occurrences, semantic tokens |
| `CompletionSession` | A separate unit for completion, so a reparse never delays the list |
| `ProjectIndex` | Declarations, types and typed references (read, write, call, names a type) of a whole folder, parsed on several workers and cached on disk |
| `IndexSnapshot` | The index at one moment. Cheap to take and never changes, so a check can read it on a worker |
| `CompileFlags` | The flags for a file: the selected build's `compile_commands.json`, then one found near the file, then defaults |
| `Quarantine` | Texts libclang crashed on |

A symbol's identity across files is its **USR**, libclang's stable name for a declaration.

**Quarantine.** libclang can recover from a crash of its own, but the same text would crash it on every pass. Every libclang parse
therefore goes through `detail::parseUnit`, `reparseUnit` and `codeCompleteAt` (`src/clangunit.cpp`), which refuse a text that crashed
before with the same flags. Don't call `clang_parseTranslationUnit` anywhere else. The LibTooling passes have no such recovery.

## cpptools_codegen

Plans edits and never writes files. Each planner (`methodinsertion.h`, `fieldinsertion.h`, `memberedits.h`, `projectedits.h`,
`delegatewiring.h`, ...) takes source text and returns text replacements in UTF-8 bytes. The caller applies them through the document
edit service. `formatting.h` wraps clang-format.

This library and `cpptools_analysis` are why the build needs LLVM built from source: llvm.org's binaries have no C++ libraries.

## classmodel

Classes, members, access levels and relations with no mention of C++. `cpptools::ClassProvider` fills it from the index, and bob
fills it from its own front end. `rules.h` turns a member's type into a relation (`std::unique_ptr<T>`: owns one;
`std::vector<std::unique_ptr<T>>`: owns many) and back again. `CodeIndex` is what checks after an edit read.

## cmakemodel

`model.h` and `fileapi.h` read what CMake says about the project: targets, sources, links, and the CMake file and line each came
from. It never interprets CMake code itself.

`CMakeFileEditor` plans the smallest text edit for "add this source" or "remove this link", or answers `Refused` with a reason, for
example when sources come from `file(GLOB)`. `newtarget.h` plans whole targets.

## paths

Opening `\\server\share`, or a link that leads there, makes Windows send the user's credentials to that server.
`paths::CheckedPath::check` classifies a path without touching the network, reading links instead of following them. Functions that
would open such a path take a `CheckedPath`, `LocalPath` or `SymbolPath` rather than a string, so a caller can't forget the check.

## mcp

`Server` handles MCP messages over a `ToolProvider`; `PipeServer` carries them on a named pipe that only the current user may open.
`JsonReply` boxes the json5 builder. Use `jget` to read a key: with plain json5 access a missing key reads as the number 0.

`cppdebug`, `cppbuild`, `git`, `claudepanel` and `scripting` are described with the features they serve, in
[build-debug-git.md](build-debug-git.md) and [automation-and-safety.md](automation-and-safety.md).

## Units: check them at every boundary

| Where | Offsets and columns |
|---|---|
| libclang, `cpptools`, `cpptools_codegen` | Bytes of UTF-8 |
| Editors, `DocumentEditService`, `lex` in the editor, MCP and Python columns, `build::FixIt` | UTF-16 code units |
| Language server style positions (bob, `LanguageController::offsetOf`) | Code points |

Lines and columns shown to people or tools are 1-based. All are `std::size_t`. `utf8ToWideOffsets` (`CppDiagnostics.h`) converts many
offsets in one pass.
