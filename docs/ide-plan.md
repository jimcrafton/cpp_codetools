# codetools++ IDE plan

Status (2026-12-15): the `codetools` app, docking, the MCP server, configure and build (I-3/I-4 first slices) are
built; the rest of milestone 1 is still planned. Each section below has its own status.

## Why

The Visual Studio extension route has cost more than it returns. VS's CMake support is weak, its
builds are hard to drive, and the host itself gets in the way: on 2026-12-14 the Claude Code VS
extension froze VS for about 25 s at the end of every turn. The core pieces already exist as our own
code: the C++ editor, the project explorer, the Designer and the debugger. What is missing is a
cohesive app around them. First wrap them, then improve them.

## Decisions (2026-12-14)

| Question | Decision |
|---|---|
| The VS extension | **Frozen.** No new VS work. The VSIX and `NativeEditControls.dll` keep building so nothing breaks. VS-only glue (C ABI, `HostServices`, `HostEditorBridge`, `VsAutomation`, the edit-thread hop) is deleted later, once the IDE has replaced what it did. |
| App target | **A new IDE executable**, built from the testharness code. `testharness` stays as the small host that `guitest` drives. |
| Build backend | **CMake presets + Ninja.** One build folder per preset, plain compiler output, and `compile_commands.json` for libclang. VS ships `ninja.exe` with its bundled CMake. |
| Milestone 1 | **The edit-build-run loop:** open folder, pick a preset, configure, build with an Output pane and clickable problems, run and debug the target, a settings file, session restore. |

## What already exists (reused, not rewritten)

All of these live in `nativeeditcontrols_core` and already run in `testharness` without VS:

- `CppEditor`: highlighting, diagnostics, find/replace, rename, minimap, folding, gutter marks.
- `DesignerEditor`: Toolbox, Properties, Document Outline, codegen and delegate wiring.
- `ProjectExplorer`: Files, Symbols, Products and Analysis views, driven by the CMake File API (`cmakemodel`).
- `DebugController` + `DebugPanels`: dbgeng launch, breakpoints, stepping, call stack, locals, watch, console.
- `DocumentTabs`: one tab per document, reload on change on disk.
- `WorkspaceInfo`: workspace roots and per-file compile flags from the File API.
- `Settings`: typed option definitions. Today VS's Options pages push the values.
- `newui`: `Frame`, `MenuBar`, `Splitter`, `UIInputManager` (actions and hotkeys), `FileWatcher`, json5, the automation server.

## Milestone 1: the edit-build-run loop

### I-0 App shell

- New target `codetools` (a working name), built from `testharness.cpp`'s main.
- The workspace follows curvy v2's design (`jimcrafton/curvy`, branch `v2`: `docs/docks-and-panels.md`,
  `docs/WorkspaceController-restructure-plan.md`, `Resources/workspace.newui`). Its docking core moves
  into newui (decided 2026-12-14; see "Docking in newui" below).
- Layout: four dock areas around the documents (top, left, right, bottom), each behind a splitter.
  The explorer is a panel in the left dock. Output and Debug are panels in a tabbed bottom dock.
  Document tabs sit in the centre. A status bar runs along the bottom.
- Structure, as in curvy: `IdeWorkspaceController` (a `FrameController`) is a thin composition root.
  It loads `codetools.newui`, builds the feature controllers and routes window events. Each feature
  controller is a `newui::Controller` owned by the root view, with its state, its wiring and its
  commands: Commands, Documents, Panels (newui's), Explorer, Output, Debug, WindowState. A small
  `IdeContext` struct of references is passed to each controller; it owns nothing.
- Commands: a registry of ids (`file.save`, `debug.stepOver`, ...). Each id has a run function, an
  enabled check, and an `Action` registered with `UIInputManager` for its key. Menu items are bound to
  command ids through a table, as in sketch and curvy. The debugger's F-keys move here.
- Window placement, dock sizes and panel state are saved and restored.
- `DocumentTabs` keeps one child window per tab for now. Moving editors into the frame's view tree
  is a separate decision, after milestone 1.

### Docking in newui (I-0, first part)

Generalized from curvy's `Panel`, `PanelDock`, `DockLayout`, `DockGeometry`, `PanelFrame`,
`PanelsController` and `popupMenu` (about 1,800 lines). These are added to newui in `3rdparty/newui` on
the `cpptools` branch. curvy keeps its own copy until it is switched over.

| curvy | newui | Change |
|---|---|---|
| `DockLayout`, `DockSide`, `PanelInfo` | same names | Pure state, unchanged apart from the namespace. |
| `Panel` | `Panel` | Chrome built in code (newui controls are not loaded from `.newui`); colours from `UIColorRole`, not curvy's `Theme`. |
| `PanelDock` | `PanelDock` (stacked) and **`TabbedPanelDock`** (new) | Both read the same `DockLayout` side. The tabbed one shows one panel at a time behind a tab strip, which is what an IDE's bottom area wants. |
| `PanelFrame` | `PanelFrame` | Unchanged (a `ToolFrame`). |
| `PanelsController` | **`DockController`** | Panels on **any** side, not only the right. Saved state is a plain `DockState` struct the app persists, not curvy's `Settings`. Status text goes out through a delegate, not `WorkspaceModel`. Menus use newui's own popup menu. |
| `workspace.newui` splitters | a naming contract | The app's `.newui` names `<side>Splitter`, `<side>Area` and `<side>AreaBody` (side = `top`, `left`, `right`, `bottom`); `DockController` finds them by those names. |

Tests move with the code: curvy's `DockLayout` rule tests (pure state) and the controller tests that
do not need synthetic input.

### I-M MCP: Claude drives the IDE (first-class, requested 2026-12-14)

**Status 2026-12-14: first slice built.** `mcp` library (src/mcp: json, server over `ToolProvider`, named pipe); cppdebug's
`McpServer` now sits on it. `ide/McpController` serves `\\.\pipe\codetools-mcp-<user>` with the eleven first tools, each run on
the UI thread; `codetools_mcp.exe` is the stdio bridge (registered in `.mcp.json` with `--no-launch`). Editors expose
`documentText`/`replaceDocumentText` (CppEditor implements them; the Designer does not yet). Tested: unit tests (cppdebug_tests,
`Mcp*`) and a live round trip through the bridge. Debugger tools DONE the same day: the IDE serves cppdebug's `debug_*` set (Standard policy) over its own session via
`DebugService(DebugSession&)`; they run on the pipe thread (session is thread-safe), so waits don't hold the window, and the
panels/gutter follow. `debug_launch` is limited to the open folder. Closing the window ends the session first, which wakes
blocked calls (live: 147 ms close during `debug_wait`). Build tools DONE 2026-12-14 (see I-4): `build_presets`,
`build_select`, `build_configure`, `build_run` (waits by default, returns the first problems), `build_cancel`, `build_status`
(`waitSeconds`), `build_output`, `list_problems`; they run on the pipe thread against the thread-safe `build::BuildSession`, and
only the start hops to the UI thread (it saves open documents and shows the panel).

The IDE is an MCP server, so Claude (or any MCP client) can open folders and files, read and edit
documents, save, run any command, read Output and Problems, and debug, in the window the user is
looking at. Every edit goes through the same editor and undo stack as typing, so the user sees it
happen and can undo it.

- **Transport:** the running IDE listens on a per-user named pipe (`\\.\pipe\codetools-mcp`,
  default security: only this user). A small stdio bridge, `codetools_mcp.exe`, is what `.mcp.json`
  launches; it relays newline-delimited JSON-RPC between stdio and the pipe, and starts `codetools`
  if none is running. Pipes need no port and no token, and keep other users out.
- **One protocol core:** the JSON-RPC/MCP handling in `src/dbg/mcp_server.cpp` becomes a shared
  `mcp` library with a tool-provider interface. `cppdebug_mcp` keeps working on it unchanged.
- **Threads:** requests arrive on the pipe thread and run on the UI thread (posted and awaited), one
  at a time, so a tool sees the same state the user does.
- **Tools, first set:** `ide_status`, `open_folder`, `list_documents`, `open_document` (path, line),
  `read_document` (text with the editor's unsaved changes), `edit_document` (replace a line/column
  range, or exact old text with new text), `save_document`, `close_document`, `list_commands`,
  `run_command` (any registry id), `read_output`. Then debugger tools on the IDE's own session (the
  `cppdebug` tool set), and build/Problems tools once I-4 exists.
- **Language-neutral:** tools speak paths, text ranges and command ids, not C++ specifics, so Python
  and bob editors get them for free.
- **Visible:** the status bar shows when a client is connected and what it last did; Output logs
  every call.

### I-1 Settings

- Our own settings file per user (`%APPDATA%\codetools++\settings.json5`), read with newui's json5
  and watched with `FileWatcher`.
- `Settings` keeps its API and `Def` keys; only the feeder changes, from VS pushing to file loading.
- An Options dialog built from a `.newui` resource.

### I-2 Workspace and session

- Open Folder, a recent-folders list, one workspace per window.
- Session restore per workspace: open tabs and carets, the selected preset and target, layout.
- Where per-workspace state lives (`.codetools/` in the folder or under `%APPDATA%`) is still open.

### I-3 Configure

- Read `CMakePresets.json` and `CMakeUserPresets.json`. A preset picker in the toolbar.
- Configure runs `cmake --preset <name>` as a child process. Its output streams into the Output pane.
- Toolchain environment: Ninja needs the MSVC environment. Capture it once from `vcvars64.bat` (run
  it, dump the environment, cache it keyed by VS install and architecture), then pass it to every
  cmake and ninja child.
- After configure, the File API reply feeds the explorer and `WorkspaceInfo`, as it does now.

### I-4 Build

**Status 2026-12-14: first slice built (with I-3's configure).** `cppbuild` library (include/build, src/build; std + Win32 +
json5): `loadPresets` (CMakePresets.json + CMakeUserPresets.json, `inherits`, `include`, `condition`, binaryDir macros; the
picker's choices are build presets plus configure presets no build preset uses), `DiagnosticParser` (MSVC/clang-cl, clang/gcc,
link, CMake multi-line, ninja; MSBuild prefixes/suffixes stripped, repeats dropped), `Process` (job object: kill ends the tree,
BELOW_NORMAL priority limit; peeks the pipe so a leftover mspdbsrv cannot keep a run alive), `captureDevEnvironment` (vswhere ->
vcvars64 `set`, cached in `%LOCALAPPDATA%\codetools\devenv.txt` keyed by install + vcvars64.bat time), `BuildSession`
(configure when there is no CMakeCache.txt, then `cmake --build --preset`/`<binaryDir>`; rebuild = `--clean-first`, clean =
`--target clean`). `ide/BuildController`: "build" and "problems" bottom panels from `buildpanel.newui`/`problemspanel.newui`,
Build menu, `build.*` commands (Ctrl+Shift+B), preset saved in the session, open documents saved before a run, click a
problem -> file at its line. Tests: `cppbuild_tests` (23, incl. a real Ninja build and a cancel); GUI tests in
`guitest/codetools_tests.cpp` (`codetools_guitests`; codetools takes `--session <file>`); newui automation gained `table`.
Later 2026-12-14: a folder with a CMakeLists.txt and no preset files gets built-in `default-debug` / `default-release`
(Ninja, `out/build/<name>`, Debug / RelWithDebInfo; configured with `-S/-B/-G`). Target picker: every configure first writes
the File API query; the targets (cmakemodel, minus generated and INTERFACE ones, applications first) are read after each run
and, in the background, when the folder or preset changes (~250 ms for this repo's 92 targets in Debug). The picked target is
what Build builds ("All targets" = none), kept in the session; MCP: `build_presets` lists targets, `build_select` takes
`target`, `build_run` target defaults to the selected one ("all" for everything). Tests: cppbuild_tests 25, codetools_guitests 3.
compile_commands.json: every configure passes `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` unless the preset sets that variable;
a Ninja/Makefiles build folder without one is configured again. The IDE hands the selected preset's build folder to
`cpptools::setProjectCompileDatabase(folder, binaryDir)`, so editors take flags from that database for files under the folder
before the old "look beside the file, newest wins" search (still the fallback). Tests: cpptools_tests 100, cppbuild_tests 26.
Not yet: problems as editor issue marks, a file watch on CMakePresets.json (re-read before each run instead); open editors
pick up a changed database only when they next look up flags.

- Build, rebuild, clean and cancel, for all targets or the selected one:
  `cmake --build --preset <name> [--target <t>]`. Low priority by default. Cancel kills the whole
  process tree.
- A diagnostics parser for MSVC, clang-cl, ninja and cmake output fills a Problems list. Clicking a
  problem opens the file at its line. The editor's existing issue marks show build errors too.
- Builds keep VS-like parallelism, but at low priority, so the IDE's own UI is never starved.

### I-5 Run and debug

- A target picker listing the executables from the File API.
- Launch options per target (arguments, working directory, environment), saved with the session.
- Run: output to the Output pane, or a console window. Debug: `DebugController` on the built exe,
  with the breakpoints already shown in the gutter. F5 builds first.

### I-6 Freeze the VS extension

- Mark it frozen in `extension/CLAUDE.md` and the README. Keep the targets building.
- List the VS-only code to delete once the IDE covers its job (see Decisions).

## This repository's own presets

To build cpp_codetools in the IDE, `CMakePresets.json` needs Ninja presets (`binaryDir`
`out/build/${presetName}`), next to or instead of today's VS-generator presets that write to `build/`.
Before that, commit the newui merge in `3rdparty/newui`. Otherwise a fresh build folder lets
FetchContent stash and pop that clone, which drops the in-progress merge.

## Testing

- Unit tests for the new pure pieces: the presets reader, the diagnostics parser, the environment
  capture, session read and write.
- GUI tests (`guitest`) for the shell: expose the IDE's root views as the testharness does. Real
  input only, never direct `onMouseDown()`-style calls.
- Each phase is checked live by the user before the next one starts.

## CMake project editing

A programmatic interface for changing CMake files: add/remove a source, add/remove a link, add a target,
set definitions and include dirs, rename a target. It edits text, it does not model CMake.

**Status 2026-12-15: first slice built (library only, no callers yet).** `include/cmakemodel/editor.h`:
`CMakeFileEditor` (one file's text) with `addSource`/`removeSource`/`addLink`/`removeLink`, each returning an
`EditPlan` (`Changed` + `TextEdit`s, `Unchanged` or `Refused`, with a reason and line); `planAddSource`/
`planRemoveSource`/`planAddLink`/`planRemoveLink` pick the file from a `cmakemodel::Model` (the declaring call, or the
call that listed the source/link), spell the source relative to that file's folder, and read through a caller-given
`ReadText` (an open editor's text, else disk). Behaviour: a new item follows the list's layout (own line with the
same indent, or same line), goes in sorted position when the list is sorted, stays clear of trailing comments, keeps
CRLF, quotes paths that need it; the declaration's list is used when it has literal sources, else a same-level
`target_sources(... PRIVATE ...)`, else the one plain `set()` of the variable it uses. Links join the matching
keyword section of a same-level call (conditional calls don't count), keep a plain signature, or get a new
`target_link_libraries` after the target's last `target_*` command. Removal takes the whole line when the item is
alone on it, drops an emptied keyword section, and removes an emptied `target_sources`/`target_link_libraries`.
`declaredAt` (the File API line) picks one of several declarations. Tests: `cmakemodel_tests` (CMakeEditor.*, 33,
including add-then-remove round trips over every declaration in this repo's CMakeLists.txt).
Later 2026-12-15: the IDE side. `BuildSession::model()` keeps the File API model the targets came from (null before a
configure or after the preset changes). `CMakeEditService` (extension/NativeEditControls) plans against the live text
through `documentEditService()` and applies there: an open CMake file gets one undoable edit (unsaved changes kept,
disk untouched), a closed one is rewritten with its BOM and line endings; a file that changed between read and write is
left alone. MCP (`ide/McpCMakeTools.cpp`): `cmake_target` (declaration, sources, links, each with its file and line),
`cmake_add_source` / `cmake_remove_source` / `cmake_add_link` / `cmake_remove_link` (`dryRun`; `configure`, default
true, saves open documents and configures the selected preset), each answering status, file, line, reason and a preview
of removed/added lines. Tests: nativeeditcontrols_tests CMakeEditService.* (5), cppbuild_tests (model). Checked live
over MCP on a scratch project: dry run, add source (disk), duplicate add (unchanged), add link + configure + build,
removals into an open unsaved editor.
Next: explorer "Add to target" / "Remove from target" (and new files from the Designer/codegen) on the same service;
then add target, definitions/include dirs, rename.

- Built from what exists: `lex::cmake::parse` (every command and argument with its exact source range,
  tolerant of half-edited files) finds where to edit; `cmakemodel` (File API) says which file/line/command
  declared a target or source (`Location`).
- An operation returns a minimal text edit (one argument added or removed, existing indentation kept,
  comments and formatting untouched) or a reason it can't. It never guesses.
- Edits go through the document edit service, so an open editor gets an undoable change; then reconfigure.
- Handled: literal arguments, and a variable set by `set()` in the same file. Refused with a reason (and the
  file opened at the line): `file(GLOB)`, targets made in `foreach`/functions, generator expressions.
- Callers: explorer (add file to target, new class, move a file between targets), Designer/codegen (new
  files land in a target), MCP tools (`cmake_add_source`, `cmake_add_link`, ...), later the Products view.
- Tests: exact before/after text, plus real files (this repo's) reconfigured after an edit.
- Home: `cmakemodel` (std + lex only).

## Scripting (future: Python)

Not needed yet, but planned: embedded Python, as in curvy (`D:\code\curvy`, see `docs/py_scripting_plan.md`
and `docs/architecture.md` there), where it has been very useful. Design for it now so it is a binding job later, not a
rewrite:

- Every IDE capability is an operation with plain-data inputs and results (strings, paths, structs), callable
  without the UI: the CMake editor above, build/configure, documents, explorer, debugger. MCP already needs
  this shape; Python bindings would wrap the same calls.
- Commands run by id (`CommandsController`), so a script can run anything a menu or key can.
- A script's changes are undoable, one step per operation (or one per `with` transaction).
- Scripts reach the IDE only through host interfaces (curvy's `scriptmodule.h` pattern), never internals.
- Curvy's runtime choices to reuse: pybind11 embed, an isolated bundled CPython (`PyConfig` isolated, no
  host Python), GIL released on the main thread, a console/REPL panel.

## Later (after milestone 1)

Docking and floating panes, find in files, a terminal pane, git status, debugger data tips, code
navigation (go to definition, find references), deeper Designer integration, deleting the VS glue.

## Open questions

1. The app's name and its executable name.
2. Per-workspace state: in the folder (`.codetools/`) or under `%APPDATA%`.
3. Whether to keep `DocumentTabs`' one-child-window-per-tab model. It was needed to host editors the
   way VS does; the IDE could put every editor in the frame's own view tree. That decision is
   foundational, so make it during I-0, not later.
