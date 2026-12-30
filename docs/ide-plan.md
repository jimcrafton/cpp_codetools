# codetools++ IDE plan

Status (2026-12-29): everything through milestone 3 is built except the Claude panel's C-7 and later and bob's own views (B-5); the C++ language core
(features 20 to 28), git, the terminal, toolbars and Python scripting are built too. [feature-roadmap.md](feature-roadmap.md) has the current
status of each feature, and [design/](design/README.md) describes the code as it is.

Status as of 2026-12-17: milestone 1 is done: the `codetools`
app and docking (I-0), the MCP server (I-M) with all of its safety work, the settings file and Options dialog (I-1), per-folder state (I-2),
configure and build with problems marked in the editors (I-3/I-4), run and debug by target (I-5), the VS extension frozen (I-6). Milestone 2: the Claude
panel C-0 to C-6 done (C-6 tried live through the MCP pipe), C-7 open. Each section below has its own status.

Related plans: [MCP pipe and tool safety](ide-mcp-security.md) (complete: §1–§5 and the paths gate),
[the Claude panel](ide-claude-panel-plan.md) (C-0 to C-5 done), [bob support](ide-bob-plan.md) (B-0 to B-2 built).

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

## Decisions (2026-12-15)

| Question | Decision |
|---|---|
| Platforms | **Windows first, ports later.** Win32, dbgeng and MSVC are fine for now; keep OS calls behind small seams (as `mcp`, `cppbuild` and `cppdebug` already do) so a port is a job, not a rewrite. |
| C++ language features | **Our own libclang/LibTooling code, not clangd.** `cpptools` (parser, `projectindex`, compile flags) and `cpptools_analysis` already do this; see "C++ language features beyond clangd" below. |
| Build systems | **CMake first, bob next, `.sln` lower priority.** bob comes in through a `build::Backend` interface ([ide-bob-plan.md](ide-bob-plan.md)); `.sln` is under "Later". |
| Claude in the IDE | **A first-class Claude chat panel on the Agent SDK** ([ide-claude-panel-plan.md](ide-claude-panel-plan.md)): a Python sidecar using the IDE's own MCP tools, approvals and per-turn undo in the panel. Do the [pipe security fixes](ide-mcp-security.md) first. |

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
  A panel can be moved to any of them that the window has (2026-12-29): drag its tab, title or window there, or use its menu. An area
  without panels is shut; dropping within 48 px of that edge opens it. Its side is saved with the layout (`PanelState::side`).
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

- **Transport:** the running IDE listens on a per-user named pipe (`\\.\pipe\codetools-mcp-<user>`). Until
  2026-12-15 it used default security (a null descriptor), which is *not* "only this user": see
  [ide-mcp-security.md](ide-mcp-security.md) §1. Now its DACL has one entry, for the current user's SID, and the
  bridge refuses a server that isn't this user's `codetools.exe`. A small stdio bridge, `codetools_mcp.exe`, is
  what `.mcp.json` launches; it relays newline-delimited JSON-RPC between stdio and the pipe, and starts
  `codetools` if none is running (never after refusing a server). Pipes need no port and no token.
- **Tool safety (built 2026-12-15, [ide-mcp-security.md](ide-mcp-security.md) §2–§3):** read-only / standard / full
  policy levels for every tool (settings file, `mcp.policy`, default standard); `open_folder` from MCP asks the user on
  a bar (Allow / Always allow / Deny, 60 s) unless the folder is open or approved; `run_command` at standard runs only
  commands marked safe for MCP.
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
  every call. Built 2026-12-15 ([ide-mcp-security.md](ide-mcp-security.md) §5): the client is named from the OS, the
  driving process and its bridge with pids (`claude.exe (pid 12) via codetools_mcp.exe (pid 34)`), in Output, the
  status bar, the request bar and `ide_status`.

### I-1 Settings

**Status 2026-12-15: the file feeder is built** (for the MCP policy, its first user). `SettingsFile`
(extension/NativeEditControls) reads `%APPDATA%\codetools++\settings.json5` (`--settings <file>` for tests) into
`Settings`; the IDE loads it at start and reloads it on change (`FileWatcher`); a key dropped from the file goes back to
its default, and a file that doesn't parse changes nothing (the problem goes to Output). Format: nested objects name a
key without its `CodeTools.` prefix, `{ mcp: { policy: "read-only" }, editor: { wordWrap: true } }`, because newui's
json5 reads only identifier keys (a quoted `"CodeTools.mcp.policy"` doesn't parse). Tests: nativeeditcontrols_tests
`SettingsFileTest.*` (3). Not yet: the Options dialog. The editors read the same `Settings` keys, but editor keys
set from the file have not been checked in the IDE. The IDE only reads this file: the Claude panel's *Always allow* wrote
`claude.alwaysAllow` back for a day and is per folder since I-2; the key still works, for every folder.

- Our own settings file per user (`%APPDATA%\codetools++\settings.json5`), read with newui's json5
  and watched with `FileWatcher`.
- `Settings` keeps its API and `Def` keys; only the feeder changes, from VS pushing to file loading.
- An Options dialog built from a `.newui` resource.

**Status 2026-12-17 (later): the Options dialog is built** (Tools > Options..., user-checked live). Mockup:
https://claude.ai/artifact/HEXbYqSrd9BFpXbmPKfun3 (the user then asked for a tree in place of the flat list). `ide/OptionsCatalog`
(no UI): the tree's groups (Text Editor > C++, Designer, Project Explorer, Claude > Panel / MCP Server) and each setting's
title, description, kind (on/off, number with range and unit, choice, note) and checks. `ide/OptionsDialog`
(`options.newui`, one `optionrow.newui` per setting): picking a group shows its settings and its subgroups'; search covers
every group; Reset puts the default back; Apply / OK write only the changes into the settings file with `lex::json5`
(`setValue`, and the new `removeValue`: a default takes its key out, and an object left empty goes too), so comments and layout
stay; a file with errors is not touched (the status line says so); then the IDE loads the file at once. "Open settings.json5"
opens it in an editor tab. Left out: the test-only automation pipe and the VS-only explorer keys; Always allow is a note (it is
per folder). Tests: `OptionsCatalog.*` (ide_tests, 6), `Json5Edit.*` (lex_tests, 3 new), `CodetoolsOptionsGui.*`
(codetools_guitests, 6: apply / OK keep the user's text, Cancel and Escape write nothing, a file with errors is left
alone, Open settings.json5 saves and opens it, keyboard choice + empty search). Not yet: Settings reaching an open editor is not
checked by a GUI test, only that the dialog reads the reloaded values.

### I-2 Workspace and session

**Status 2026-12-17: built, user-checked live.** Decision (open question 2): per-workspace state lives in the opened folder, in `.codetools\`,
as VS does with `.vs\`. When the IDE makes that folder it also writes `.codetools\.gitignore` that hides all but `scripts\` and `project.json5`; an existing
folder is left as it is. A cloned repo can ship its own `.codetools\`, so **nothing read from it grants a permission**.
The places:

| Where | What |
|---|---|
| `%LOCALAPPDATA%\codetools\session.json5` | window, recent folders (10), last folder, folders MCP may open (`mcpApprovedFolders`) |
| `<folder>\.codetools\project.json5` | what the project says for every clone: where its installer settings are |
| `<folder>\.codetools\workspace.json5` | docks, open tabs (path, line, column, first visible line, active), preset and target, launch settings per target |
| `%LOCALAPPDATA%\codetools\workspaces\<key>\private.json5` | MCP-approved files, dumps and reads; the Claude panel's *Always allow* groups; open tabs outside the folder; the "Start Debugging..." launch. Later the Claude conversations (C-5) |

- `<key>` is the folder's name and a hash of where it really is (`paths::CheckedPath::target()`, lower-cased, no trailing
  slash). The file also names its folder and is not used for another one. With `--session <file>` the private states are in
  `workspaces\` next to that file.
- Approval or always-allow keys in `workspace.json5` are ignored, and Output says so once per opening. Its tabs are only
  opened when they are really inside the folder (an open document is one the MCP tools may read). A `.codetools\` that is a
  link leading out of the folder is neither read nor written.
- Opening a folder saves the last one's state, closes its tabs and restores the new one's. A tab with unsaved edits stays
  open, with a line in Output. A folder new to the IDE keeps the current layout. Files that are gone are skipped, with a line
  in Output. Nothing is built or started.
- (User-checked live 2026-12-17.) Ctrl+W and closing the window ask about unsaved edits first: save, don't save, or cancel, one question for all the files
  (`DocumentsController::closeActive()` / `mayCloseAll()`). If one can't be saved, nothing closes. When Windows
  shuts down or signs out, the IDE asks it to wait while files have unsaved edits (`IdeWindowController::sessionMayEnd()`);
  Windows shows the reason, and the user can still go on and lose them.
- File > Open Recent: newest first; missing folders are disabled, *Remove Missing Folders* and *Clear List* below. A folder
  on a network is never probed. At start the last folder opens unless `--no-restore` or a folder is given.
- An older `session.json5` (no `version`) is split over the three places once, for its folder; existing files win.
- Code: `ide/Session`, `ide/Workspace` (files and rules), `ide/WorkspaceController` (save, restore, the menu). Tests:
  `ide_tests`, `codetools_guitests` `CodetoolsWorkspaceGui.*`.
- Not yet: the Designer's view position (its tab comes back, at the top).

- Open Folder, a recent-folders list, one workspace per window.
- Session restore per workspace: open tabs and carets, the selected preset and target, layout.
- Where per-workspace state lives: decided, see above.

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
Not yet: a file watch on CMakePresets.json (re-read before each run instead); open editors pick up a changed database only
when they next look up flags.

**Status 2026-12-17: problems are marked in the editors.** A build's errors and warnings get the squiggle, the message after
the line, the minimap tick and the place in "1 of N problems" that libclang's diagnostics have, as "Build error C2065: ...".
Each preset has its own style layer (`HighlightController::kBuildLayer` on), so its marks move with edits and are replaced by
its next Build or Rebuild; another preset's stay. `NativeEditor::showBuildProblems(source, run, problems)` adds only what is
new, so marks already there are not put back where the compiler saw them. A file opened after the build gets them too. They
are dropped when a file is reloaded from disk after someone else changed it. Resting the pointer on any problem, libclang's
or the build's, shows its message in a tooltip (`newui::TextController::characterAt`). Tests: `BuildProblems.*`
(nativeeditcontrols_tests), `CodetoolsRunGui.ACompileErrorStartsNothing...` (codetools_guitests).
User-checked live 2026-12-17. Open (come back to): when libclang and the build flag the same line, the text after the line
shows only libclang's message; the build's is only in the tooltip and Problems. Decide whether to show both when they differ.

- Build, rebuild, clean and cancel, for all targets or the selected one:
  `cmake --build --preset <name> [--target <t>]`. Low priority by default. Cancel kills the whole
  process tree.
- A diagnostics parser for MSVC, clang-cl, ninja and cmake output fills a Problems list. Clicking a
  problem opens the file at its line. The editor's existing issue marks show build errors too.
- Builds keep VS-like parallelism, but at low priority, so the IDE's own UI is never starved.

### I-5 Run and debug

**Status 2026-12-17: built, user-checked live.** `ide/RunController` (keys, order of things) and `ide/RunTarget` (what to start, no UI):

- **F5** builds the selected target and, if the build succeeded, debugs its output; while debugging it continues.
  **Ctrl+F5** does the same and runs it without the debugger. **Shift+F5** stops either, or the build they wait for. With
  "All targets" selected, the only application is the one; with several, the status bar asks for a pick. A failed build
  starts nothing and shows Problems. Ctrl+F5 was the "Start Debugging..." dialog's key; the dialog stays in the menu.
- Debug > **Launch Settings...** (`launchsettings.newui`): arguments, working folder (default: the exe's; relative to the
  opened folder), environment (`NAME=value` lines, `%NAME%` expanded, empty value removes). Kept in
  `.codetools\workspace.json5` and used only when the user starts something. Because a cloned repo can ship them, a program or
  working folder on another computer is refused before it is looked at.
- A run program's stdout and stderr go to the Output panel's **Program** tab, through `build::Process`; its job ends it on
  Stop and when the IDE closes. It has no console: stdin is empty, and a program that buffers its output shows it late.
- In a folder without CMake, or after `--debug-exe`, F5 and Ctrl+F5 use the "Start Debugging..." dialog's last program.
- No MCP tool runs a program, and `run_command` refuses `run.start` and `debug.continue`.
- Tests: `ide_tests` `RunTarget.*`, `cppdebug_tests` (the launch's environment), `codetools_guitests` `CodetoolsRunGui.*`.
- Not yet: a console window for programs that read input.

**Next: run and debug from the Products tab (user, 2026-12-22).** Selecting an application in the Explorer's
Products tab should let the user run it with or without the debugger, and Debug → Start Debugging... should fill in
the selected product. Today nothing in the Products tab runs anything, and the dialog (`DebugLaunchDialog`, from
`debug.start` in `DebuggerController`) opens with the last free-form launch (`launch_`), ignoring the selection.
- **As built (2026-12-28).** GUI tests `CodetoolsRunGui.AProduct*` and `ABobProduct*`. As below, except:
  - `onRunProduct(explorer, target, ProductAction)`: Debug, Run, Build, LaunchSettings or MakeStartup, not only a bool.
  - A library's disabled items say "(a library, not a program)": Launch Settings has no host-program field to point to yet.
  - The dialog's source line, "Build first" and "Save as this target's launch settings" are `DebugLaunchSource`; other callers
    don't pass one and see none of it. Picking another exe hides the two check boxes: it is no longer the target's.
  - The pre-fill order is `prefillLaunch` (`ide/RunTarget.h`). Settings that a start would refuse (another computer) are left
    out of the dialog, and its source line says why.
  - "Has the focus or was the last panel used" is `ProjectExplorer::hasFocus()`: newui's menu bar no longer clears the focus
    when a menu is opened, as toolbars already didn't.
  - A one-off launch belongs to no target, so Restart repeats it as it was, not with the target's launch settings.
  - bob: exe and windows targets are applications with everything above; uefi ones run (QEMU) but can't be debugged, and a
    freestanding one has no actions, because nothing here can start it.
- **The product a row stands for:** the selected row, or the nearest product row above it (a source file under an
  application counts as that application). It counts only for `ProductKind::Application`, and for `Test`, which is
  an executable too. Libraries, tools and inputs are not runnable.
- **On a runnable product row:**
  - The context menu gets **Start Debugging** (F5's action for that target: build, then debug), **Start Without
    Debugging** (Ctrl+F5's: build, then run with output in the Program tab), **Build**, **Launch Settings…** (that
    target's), and **Set as Startup Target** (selects it in the Build panel's target list, later the Build toolbar's,
    feature 39, so plain F5 / Ctrl+F5 use it from then on).
  - Two small buttons appear at the row's right edge on hover and on the selected row: ▶ Run and a debug icon, with
    tooltips "Start Without Debugging" / "Start Debugging".
  - Double-click keeps what it does today. Running stays an explicit choice, so a double-click never starts a program.
- **These act on the product chosen, not the startup target.** Running one doesn't change the selected target unless
  Set as Startup Target is used (Visual Studio's "Debug → Start New Instance" behaves the same way). The build is that
  target's only.
  - `RunController::begin(mode)` gets a target argument; today it always reads the build's selected target.
  - The rest stays as it is: `pickRunTarget`, `makeLaunchPlan` with that target's `LaunchSettings`, the same refusal
    of settings from another computer, Shift+F5 to stop.
- **A library row** gets the same two items disabled, with the reason ("a library: pick a host program in Launch
  Settings"). Feature 34's host-program field enables them later. **A test row** also gets **Run Tests** once feature
  32 (GoogleTest) lands.
- **Start Debugging… filled in from the selection.** When the dialog opens, its fields come from the first of these
  that applies:
  1. The Explorer's selected runnable product, when the Explorer is in Products mode and has the focus or was the
     last panel used. The fields are the target's artifact (from the File API), and the arguments, working folder and
     environment from its Launch Settings.
  2. The Build panel's selected target, when it is runnable.
  3. The last launch (`launch_`), as today.
  - The dialog's title line says where the values came from ("From the Products tab: codetools"), so a pre-filled
    exe is never a surprise.
  - Changing a field there is a one-off launch. It doesn't write the target's Launch Settings; a "Save as this
    target's launch settings" check box does.
  - The dialog has no environment field: a product's environment is carried over and named in the title line.
  - An artifact that isn't built yet: the dialog offers "Build first" (checked), which builds that target before the
    launch, as F5 does.
- **Where:**
  - `ProjectExplorer` (`extension/NativeEditControls`, shared with the frozen VSIX: no new work there beyond what the
    IDE needs) gets `selectedProduct()` (the target name, or none) and a Delegate `onRunProduct(explorer, target,
    debug)`, connected by the IDE with `connect`. It adds the menu items and row buttons only when that delegate has
    a connection, so the VSIX shows nothing new.
  - `DebuggerController`'s `debug.start` asks for the product through a query Delegate (CLAUDE.md: a query is a
    Delegate whose last parameter is the result, called with `syncCallFirst`) and fills `DebugLaunchDialog::setContext`
    from it.
- **Tests:**
  - Unit: the product for a selected row (the row itself, a file under it, a library, nothing selected); the dialog's
    pre-fill order.
  - GUI (`CodetoolsRunGui`):
    - Start Without Debugging on a product row builds that target and shows its output, while the Build panel's
      selected target stays unchanged.
    - Start Debugging on a row stops at a breakpoint.
    - Debug → Start Debugging… with a product selected shows its exe and launch arguments.
    - Set as Startup Target changes the Build panel's selection.

- A target picker listing the executables from the File API.
- Launch options per target (arguments, working directory, environment), saved with the session.
- Run: output to the Output pane, or a console window. Debug: `DebugController` on the built exe,
  with the breakpoints already shown in the gutter. F5 builds first.

### I-6 Freeze the VS extension

**Status 2026-12-17: done.** Frozen notes are in `extension/CLAUDE.md`, `CLAUDE.md` (moved from `docs/` 2026-12-18) and `docs/README.md`. The targets
keep building (`NativeEditControls` and the VSIX); nothing below is deleted yet.

- Mark it frozen in `extension/CLAUDE.md` and the README. Keep the targets building.
- List the VS-only code to delete once the IDE covers its job (see Decisions).

**What goes, and what each part did for VS.** Delete it all in one change, once the blockers further down are cleared.
The IDE column says what already does the same job.

| Code | What it did in VS | In the IDE |
|---|---|---|
| `extension/CodeToolsVsix/` (the C# package, `.csproj`, `.vsct`, manifest, `CodeToolsSettings.registration.json`), `extension/codetools++.sln`, `extension/NuGet.Config` | Editor factory and panes, tool window, Options pages (`OptionsStorage`), theme (`ThemeTracker`), workspace and active document (`WorkspaceTracker`, `ActiveDocumentTracker`), cross-document edits (`HostDocumentEditor`, `HostEditPlan`), opening a file at a line (`HostDocumentOpener`), the Output pane logger | `codetools` itself: DocumentsController, docking, Options dialog (I-1), WorkspaceController (I-2), Output panel |
| `NativeEditControls` SHARED target: `NativeEditControlApi.cpp/.h` (the C ABI), `dllmain.cpp`, `NativeEditControl.rc` | The DLL the C# side loads | Not needed: the IDE links `nativeeditcontrols_core` |
| `HostServices.h`, `HostEditorBridge.cpp/.h` | The versioned callback table and the async route into VS's open documents | DocumentEditService's registry and disk routes stay; only the VS host route goes |
| `HostLocationOpener.cpp/.h` | Asks VS to open a file at a line | DocumentsController::openAt; NativeEditor and ExplorerToolWindow callers move to a plain "open at" hook |
| `NativeToolWindow.cpp/.h`, `ExplorerToolWindow.cpp/.h` | Hosts the explorer inside a VS tool window | ExplorerController |
| `VsAutomation.cpp/.h`, `AutomationHook.h`, option `CPPTOOLS_VS_AUTOMATION`, `Settings::kAutomationPipe`, the `build-vsauto/` folder | GUI automation inside the VS-hosted DLL | newui_automation in `codetools` and `testharness` |
| `NativeEditManager`'s edit thread (`startRunLoop`, `runOnEditThread`, `flushQueuedLogs`) | Ran editors on their own thread so VS's UI thread never waited | The IDE runs everything on its UI thread; keep `createEditor` and `moduleHandle` |
| The host log sink in `Logging.cpp/.h` | Sent log lines to VS's Output pane | OutputController |
| `guitest`: `App::VisualStudio`, `GuiTestVs.*` (`--vs-folder=`) | Drove the Experimental instance | `codetools_guitests` |
| `.mcp.json` vs-debug entry, `.claude/vs-mcp-shim.ps1` (local, untracked) | Claude Code driving VS's debugger | `cppdebug_mcp` and the IDE's own debugger tools |
| Comments that say "VS pushes" (`Settings.h`, `ThemeEvents.h`) | | Reword when the code goes |

**Stays:** everything else in `extension/NativeEditControls` (it is `nativeeditcontrols_core`, the IDE's editors, explorer,
designer and debugger panels), `Settings` and `SettingsFile`, `ThemeEvents` (the IDE needs a caller, below), `testharness`.
Moving the folder out of `extension/` is a separate rename, after the delete.

**Blockers before the delete:**
- Theme: in VS, `ThemeTracker` fired `ThemeEvents` when the theme changed. The IDE never fires it, so on a Windows light/dark
  switch open editors and the Claude panel keep the colors they were built with (tracker IDE-08).
  **Seen by the user 2026-12-22** (screenshots `Screenshot 2026-12-22 114150.png` and `114333.png` in the user's
  Pictures\Screenshots). After switching Windows 11 to dark mode with the IDE open:
  - **Stay light (white):** the window's title bar; the Explorer panel's chrome (the "C++ PROJECT EXPLORER" header area,
    the Files/Symbols/... segmented control, the folder line, the "Indexing 375 of 602" status line); the document tab
    strip; the bottom dock's tab strip (Output, Build, Problems, Debug, Claude Log) and the Build toolbar row
    (preset/target lists, Configure/Build/Rebuild/Clean/Cancel).
  - **Turn dark:** the menu bar, the editor, the Explorer's filter box, chips and tree, the Build output, the Claude panel.
  - **Unreadable in the Claude panel:** inline code (`` `name` ``) draws white text on a light background.
    `ClaudePanel::applyStyles` (`ide/ClaudePanel.cpp:530`) sets `kCodeStyle`'s background from the Fonts and Colors
    look (`Item::Background`) but its colour from `Item::Text`, which falls back to `Color::null()` when that part
    is not set, so the text inherits the theme's default. Likely sequence: styles built while Windows was light
    (light code background, no explicit text colour), then Windows switched. The default text turned white, but
    `applyStyles` never ran again because its `ThemeEvents` connection is never fired in the IDE. Code blocks
    (`kCodeBlockStyle`) have the same pairing.
  - **Causes to fix:**
    1. Nothing in `ide/` or newui handles the Windows change (`WM_SETTINGCHANGE` with `"ImmersiveColorSet"`). Handle it
       in the IDE window, have `UIColorManager` re-read the mode, and fire `ThemeEvents` (and newui's own colour
       change), so every view that caches colours rebuilds them.
    2. The title bar: `DwmSetWindowAttribute(DWMWA_USE_IMMERSIVE_DARK_MODE)` on the IDE's windows (and its dialogs),
       at creation and on each change.
    3. The chrome that stays light caches its colours when built, or uses roles that don't change with the mode. Check
       each listed view's background role and make it re-read on the change.
    4. Claude panel: never set a background without the matching foreground. `kCodeStyle` and `kCodeBlockStyle` take
       both from the look, or both from roles. Also check `MutedText` and `LinkText` contrast on the dark code
       background.
  - Test: a GUI test that switches the IDE's mode (a test hook, not the real Windows setting) and reads the background
    colours of the views above through automation; a unit test that `applyStyles` sets the code text colour whenever
    it sets the code background.
  - **As built (2026-12-28), IDE-08.** newui's `Frame` re-reads the mode on `WM_SETTINGCHANGE` "ImmersiveColorSet" and every view
    follows its roles; it now also sets `DWMWA_USE_IMMERSIVE_DARK_MODE` on every window it makes (dialogs too), at creation
    and on each change. `IdeWindowController` passes the change on as `ThemeEvents`, once per switch. The Explorer stayed
    light because `explorer.newui` gave its fill a role's *name as a colour*, which is read once, at load: such fills and
    text colours in all `.newui` files are now `backgroundRole` / `borderRole` / `textRole`, which are read again. Use those
    in new files. The tab strips and toolbars already followed. The Claude panel's code takes background and text together
    (`codeColors` in HighlightController). Tests: `ThemeMcp.EveryViewFollowsASwitch` (no input; newui automation's `darkMode`
    command, then no 16-pixel cell of the window or the editor may still have the other mode's background),
    `FrameDarkTitleBar`, `EditorAppearanceLook.CodeOutsideAnEditor...`. Not covered: dialogs and panels that weren't open.
- Anything the user still opens in VS with codetools++ day to day: ask before deleting.

**newui bug: a menu-bar item stays highlighted (found by the user 2026-12-22, screenshot
`Screenshot 2026-12-22 115903.png`).** The menu bar highlights the item under the mouse. After clicking one and its menu
drops down, moving the mouse away leaves a highlight stuck: in the screenshot the Debug menu is open while **View** is
still highlighted and Debug isn't. It belongs in newui's `todo.txt` (not edited from here: the file isn't valid UTF-8,
and saving it through the editor could change its encoding).
- **Root cause (read in the code):** `RootView::handleMessage`'s `WM_MOUSEMOVE` arms `TrackMouseEvent(TME_LEAVE)`
  only while `mouseEnteredControl_` is false, then sets it true (`rootview.cpp:1628`, `:1645`). Nothing ever sets it
  back to false (the `WM_MOUSELEAVE` case at `:1668` doesn't), so leave tracking is armed once per window lifetime.
  After the first time the cursor leaves the window, no `WM_MOUSELEAVE` ever comes again, and
  `updateHoveredSubView(nullptr)` (`mouseLeft`, `:1098`) never runs. Any view the cursor leaves *by leaving the
  window* keeps `setHighlighted(true)`.
- **Why menus show it most:** the drop-down is `TrackPopupMenuEx`, a separate window with its own modal loop and
  capture (`menus.cpp:384`). The cursor goes straight from the bar button into the popup, so the RootView sees no
  move to another subview and, with tracking dead, no leave. The same applies to any popup, tooltip window or other
  app the cursor moves into, and to any hover-highlighted view (toolbar buttons, tabs), not just the menu bar.
- **Fix:**
  1. In `WM_MOUSELEAVE`: `mouseEnteredControl_ = false;` before `mouseLeft(...)`, so the next move re-arms tracking.
  2. `ContextMenu::show` (and `MenuBarButtonClicked`): draw the clicked bar item in its open/pressed state while the
     menu is open (`ThemedMenuBarItemStyle::pressed`), as Windows' own menu bar does. When `TrackPopupMenuEx`
     returns, clear it and re-hit-test the hover at the current cursor position (`GetCursorPos` → the RootView's hover
     update), since the RootView saw no mouse messages during the menu's loop.
  3. Real menu-bar behaviour, also missing: with one menu open, moving over another bar item should switch to that
     menu, and Left / Right should move between menus. That needs a `WH_MSGFILTER` hook (`MSGF_MENU`) during
     `TrackPopupMenuEx`: on a mouse move over another bar button, `EndMenu()` and open that one. Clicking the open
     item's own button again should close the menu, not reopen it.
- **Tests** (newui unit tests, through `TestOwner` and synthesized messages): after a `WM_MOUSELEAVE`, the next
  `WM_MOUSEMOVE` re-arms tracking and a second leave clears the hover; the hovered view is not highlighted after a
  leave. GUI test (guitest): open View, move to the Explorer, the View item is not highlighted; open View, move over
  Debug, the Debug menu opens.
- **Timing:** newui changes wait for lane 2 (the newui branch merge, `feature-roadmap.md` "Parallel work"). Fix 1 is a
  one-line change, worth a small separate commit agreed with that merge, since it affects every hover in every app.

- **As built (2026-12-28).** Fixes 1 and 2: `WM_MOUSELEAVE` re-arms the tracking (`RootViewHover.*`); the open menu's item is
  drawn pressed, and `ContextMenu::onClosed` clears that and calls `RootView::refreshHover()` before the chosen command runs
  (`MenuBarGui.*`). **Not built:** fix 3 (moving to another item, or Left / Right, with a menu open).

### libclang quarantine (2026-12-28; part A of bob's crash containment plan)

libclang recovers from a crash in a parse, a reparse or a completion, but the same text would crash it again on every pass.
`cpptools::Quarantine` holds a text it crashed on (a hash of the text and of the flags, 8 per file) and every libclang parse in
the process goes through `detail::parseUnit` / `reparseUnit` / `codeCompleteAt` (`src/clangunit.cpp`), which refuse it: the
editor, completion, the index, the class API, edit checks and the Designer's binding check. Lifted by other text or flags, or by
"Try again" on the tab's line ("C++ analysis stopped for this file: libclang crashed"); Problems has one row, Output the call,
the file and the flags. Find References says which files were left out. An edit check of such a file reports "not checked"
rather than no errors.
- The LibTooling passes (inactive `#if` code, Analysis) don't run on a held text, but have no recovery of their own: a crash in
  one that libclang survived ends the IDE. So does one in a walk over the tree (`clang_visitChildren`, hover, colors by
  meaning). Moving C++ analysis to another process would fix both.
- Tests: `QuarantineTest.*` (a fault hook, and a real crash with `#pragma clang __debug parser_crash`),
  `CodetoolsRunGui.ACrashInLibclang...`. Not with `__debug crash`: that one leaves an `llvm::Timer` of the crashed stack in a global
  list, and the next one writes into it, which ended the test's process in a few percent of the runs (found 2026-12-30: 0 of 2,000
  since). The GUI test hasn't been run since that change.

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
Later 2026-12-15: the IDE side. `BuildSession::model()` (since B-0: `CMakeBackend::model()`, through
`session.cmakeBackend()`) keeps the File API model the targets came from (null before a
configure or after the preset changes). `CMakeEditService` (extension/NativeEditControls) plans against the live text
through `documentEditService()` and applies there: an open CMake file gets one undoable edit (unsaved changes kept,
disk untouched), a closed one is rewritten with its BOM and line endings; a file that changed between read and write is
left alone. MCP (`ide/McpCMakeTools.cpp`): `cmake_target` (declaration, sources, links, each with its file and line),
`cmake_add_source` / `cmake_remove_source` / `cmake_add_link` / `cmake_remove_link` (`dryRun`; `configure`, default
true, saves open documents and configures the selected preset), each answering status, file, line, reason and a preview
of removed/added lines. Tests: nativeeditcontrols_tests CMakeEditService.* (5), cppbuild_tests (model). Checked live
over MCP on a scratch project: dry run, add source (disk), duplicate add (unchanged), add link + configure + build,
removals into an open unsaved editor.
**Status 2026-12-22: NP-0 New File is built** (feature 34). Ctrl+N and File > New File... (`file.newFile`), and New File... /
New Folder... on a folder of the explorer's Files view (or the space under its rows: the opened folder).
- `ide/NewFile` (no UI): the kinds and their text (`.cpp`/`.h` pair, `.h`, `.cpp`, `.newui`, `.json5`, `.md`, plain), the
  name and folder checks, writing (all or none, never over a file already there) and `targetsFor`, which orders the targets
  for a folder: those with files in it, most first, then those of the nearest folder above.
- `ide/NewFileDialog` (`Resources/newfile.newui`): the folder starts as the active document's, else the opened one. "Add to
  target" shows for a `.cpp` or a pair in a configured CMake project; a target with files in exactly that folder is
  preselected, else "Don't add to a target". An edit CMake can't take is refused in the dialog, before anything is written.
- `ide/NewFileController`: writes the files, adds the `.cpp` (not the header) through `CMakeEditService`, configures (which
  saves the open documents, as `cmake_add_source` does), and opens the files.
- Tests: ide_tests `NewFile*`, codetools_guitests `NewFileGui*`. Not here yet: bob targets, MCP tools (NP-4), and Add Class
  still picks its target by its own rule (the first with a file near).

**Status 2026-12-22: NP-1 Add Target is built** (feature 34). A "+" at the right of the Products
view's rows: on Applications, Libraries and Tests it makes a target, on a target's Sources and Links it adds to it. The name is
typed in a new row in place; Enter adds, Escape or leaving the field writes nothing, and a refusal shows under the field.
- `ProjectModel` (extension/NativeEditControls): what Products shows, in no build system's terms (headings, targets, lists), and
  what a "+" offers and plans. `CMakeProjectModel` and `BobProjectModel` are in `ide/` (they use New File's code and
  `build::bob`); the explorer has a read-only CMake one of its own, so the VSIX has no "+". `ide/AddTargetController` picks the
  model by the build backend's kind and carries a plan out: files written, edits applied through the document edit service (all
  or nothing), configure, the new file opened. The row says "configuring..." until CMake lists it. A `.sln`/`.slnx` model would
  be another subclass.
- `cmakemodel/newtarget.h` plans it. A target gets a new folder of its name beside the others of its kind, with a
  `CMakeLists.txt` and a starter file; the nearest `CMakeLists.txt` above that the project reads gets the `add_subdirectory`.
  Shared libraries export everything (`WINDOWS_EXPORT_ALL_SYMBOLS`), and a program that links one gets a post-build copy of the
  DLL. A test links the project's GoogleTest; without one it asks, then adds a `FetchContent` pinned to 1.17.0.
- Sources offers the folder's `.cpp` files no target has (another name makes the file), Links the project's libraries that don't
  need the target (another name is a system library).
- bob: targets from `bob.json5`, with one "Modules" list (what the main file imports, directly or not). "+" adds the entry
  (comments kept) and a starter file, or the `import` and its module. Nothing to configure. Freestanding targets stay a hand edit.
- Not here: a dialog (`Project > Add Target...`, for choosing another folder), adding to an existing folder's `CMakeLists.txt`,
  `ctest` registration.
- Tests: cmakemodel_tests `NewTargetPlan*` (one configures, builds and runs all four kinds, with a stand-in GoogleTest), ide_tests
  `ProjectModelTest*`, nativeeditcontrols_tests `ExplorerProducts*`, codetools_guitests `AddTargetGui*`.

**Status 2026-12-22: NP-2 New Project is built** (feature 34). File > New Project... (`file.newProject`): template, name,
location and, for the CMake ones, a GoogleTest tick. Create writes the files, opens the new folder as Open Folder does,
configures it (Debug, the first preset) and shows its main file.
- Templates are folders in `ide/Resources/templates`: console app, static library, bob program. `ide/ProjectTemplates.h` says
  what goes in one (`template.json5`, `{{name}}`, `{{ident}}`, lines and a folder kept only when the option is ticked, a shared
  `_cmake` base). A new one needs no code. They can't run commands or write outside the new folder.
- The user's own go in `templates` beside `settings.json5`. An opened folder's are not read: a cloned repository could offer
  files to build and run.
- New CMake projects are C++20 at `/W4`, with Ninja Debug and Release presets building into `out/`. The tick downloads GoogleTest,
  pinned to 1.17.0 as in Add Target.
- `ide/NewProjectController` asks about unsaved class edits before writing. `NewFile`'s `writeNewFiles` writes all or nothing. The
  last location is kept in the session file.
- Tests: ide_tests `ProjectTemplates*` (they configure, build and run the CMake ones with a stand-in GoogleTest, and build the
  bob one), codetools_guitests `NewProjectGui*`. NP-3's templates are below.

**Status 2026-12-23: Tools and Directories is built** (NP-3's first step). Tools > Options > Build > Tools and Directories holds
folders used for every project, in the user's `settings.json5`; an opened folder's `.codetools` can't set them.
- Tool folders go first on `PATH` for CMake builds, include and library folders last on `INCLUDE` and `LIB`
  (`build/directories.h`, applied in `CMakeBackend::prepare` from the next run). Visual Studio generator presets don't read the
  last two, and Ninja doesn't rebuild when they change. A folder that isn't there is left out, with a line in Output.
- The editor searches the include folders after the project's own (`WorkspaceInfo::setIncludeFolders`).
- Named folders (`newui=D:\code\newui`) are what New Project starts a template's own-folder field with.
- bob root, QEMU and OVMF moved to this page; their settings keys are unchanged.
- Tests: cppbuild_tests `BuildDirectories*` (one builds with Ninja), nativeeditcontrols_tests `WorkspaceInfoTest*`, ide_tests
  `OptionsCatalog*`, codetools_guitests `CodetoolsOptionsGui*`.

**Status 2026-12-26: Build Installer is built** (feature 40, MSI only). `build/installer.h`, `build/installerconfig.h`,
`ide/InstallerSettingsDialog`.
- Build > **Build Installer** builds the preset's `all`, collects the files with the project's `install()` rules, and runs
  `winstaller build installer.json5`. The MSI is `<build folder>/installer/<opened folder's name>.msi`; **Show Installer in
  Explorer** selects it. The IDE never installs it, and signing is done outside the IDE.
- The files are collected in `installer/codetools-stage` in the build folder, emptied by every run. An `install()` rule with an
  absolute `DESTINATION` is an error: it would write outside that folder.
- bob has no install step: the config's own `source` is what ships.
- The settings file is `installer.json5` in the opened folder, unless the project names another place in it: **Settings file** in Installer
  Settings, kept as `installer` in `.codetools/project.json5`. That file is the project's, for bob and CMake alike, and goes into git
  (a `.codetools/.gitignore` from before 2026-12-29 hides it: `git add -f`). A place outside the folder is refused. The file's own `icon`
  and `source` paths start from the folder it is in.
- winstaller's errors go to Problems, at their line in `installer.json5`. A Debug build gives a warning.
- Build > **Installer Settings...** makes or changes `installer.json5`; comments and other keys stay. The id is locked once the
  file has one. Two or more shortcuts or file types are edited in the file.
- `winstaller.exe`: the option in Tools and Directories, then beside `codetools.exe` (our installer puts it there, and so does a build
  here when `CPPCODETOOLS_WINSTALLER_ROOT` has a Release one), then `PATH`.
- `version: "build"` (typed in the dialog or the file) takes the version from `<build folder>/installer/version.txt`, which an
  `install()` rule of the project has to write. Without it the run fails.
- **codetools itself** (2026-12-29): open this repo, pick the preset **Installer**, Build > Build Installer. The preset has a build folder of
  its own (`out/ninja/installer`), so the running IDE isn't replaced, and no tests or GUI test automation.
  `cmake/installcheck.cmake` refuses any other build, and gives the version from `VERSION.state`. `tools/installer/package.py` does the
  same from the command line, and checks the files. `claude.exe` isn't shipped: the Claude panel uses the user's own. The config is `deploy/installer.json5`,
  as `.codetools/project.json5` says.
- The templates with a program have `install()` rules, with the C++ runtime. The static library has none.
- MCP's `run_command` can't run these commands at the standard policy: they can open a dialog.
- Tests: cppbuild_tests `Installer*` (real MSIs, never installed), ide_tests `ProjectTemplates*`, codetools_guitests
  `CodetoolsInstallerGui*` (`DISABLED_CodetoolsPacksItself` builds the preset, so it runs only when asked for).

**Status 2026-12-23: NP-3's templates are built** (feature 34): shared library with a program that uses it, bob library with a
program that imports it, C++ app + bob DLL, and newui app.
- `template.json5` can now name the program F5 starts (`run`), target names the project already has (`taken`), and a folder of
  the user's own (`local`). The dialog shows that folder as a field; it starts as the named folder of that name (bob: else the
  bob root). Its path goes into the gitignored `CMakeUserPresets.json` as "Debug (local)" and "Release (local)", and the first
  is selected. Empty: newui is downloaded, bobc is looked for in `BOB_ROOT`, then `PATH`.
- newui app: C++20, pinned to newui's `cpptools` at `9074fec` (what codetools builds against), needs Python 3
  and CMake 3.28. To move the pin, change `GIT_TAG` in `templates/newui/CMakeLists.txt`.
- C++ app + bob DLL: `bobc --dll` runs as a custom command, and its import library and C header are used as an imported target.
- bob builds: a module that is also a `bobdll` target (same name and file) is built as that DLL wherever a Windows program
  imports it, not as a static library too. `uefi` and `freestanding` targets still link it in.
- Left out: a bob-only template for C-interface DLLs (importing the library in bob doesn't go through its C DLL), and a host
  program in Launch Settings.
- Tests: ide_tests `ProjectTemplates*` (real builds; newui only configures there), cppbuild_tests `BobProject*`,
  codetools_guitests `NewProjectGui*`.

**Status 2026-12-24: NP-4 is built** (feature 34): New File, Add Target and New Project for Claude and other MCP clients, and for
Python scripts.
- One code path: `scripting::CreateHost` (`include/scripting/idehosts.h`). `ide/ProjectCreator` has the checks, plans and writes
  and needs no window; `ide/hosts/CreateHostController` gives it the IDE's folder, tabs, builds and Products view. The three
  dialogs, `ide/McpCreateTools.cpp` and `src/scripting/scriptcreate.cpp` call it.
- `folder` is where the thing goes: a target's or project's own folder, named after it, is made in it. A bob target's main file
  goes in it. Add target can take its own sources instead of the starter files, and links (bob: modules to import).
- MCP: `new_file` and `add_target` write under the open folder only. A target's question (GoogleTest's download) and every
  `new_project` go to the request bar, at the full policy too ([ide-mcp-security.md](ide-mcp-security.md), "Creating").
- "Undo this turn" and a script run's undo delete the files they created, and the folders made for them once empty, unless a file
  was changed since. A new project is not undone.
- Python: [py-codetools-module.md](py-codetools-module.md), "Creating files, targets and projects".
- Tests: ide_tests `ProjectCreatorTest*`, scripting_tests `IdeModule*`, nativeeditcontrols_tests `ClassEdits*`, codetools_guitests
  `CodetoolsMcpGui.CreatesFilesAndTargetsInTheProject`, `.ANewProjectAlwaysAsksAndOpensInTheWindow`,
  `CodetoolsClaudeGui.UndoThisTurnDeletesTheFileItCreatedUnlessItChanged`,
  `ScriptingGui.AScriptCreatesAFileAndATargetAndOneUndoTakesThemBack`.

Next: explorer "Add to target" / "Remove from target" for existing files (and new files from the Designer/codegen) on the same service;
then definitions/include dirs, rename. Add target is also what New Project builds on (proposed
2026-12-21: [feature-roadmap.md](feature-roadmap.md) feature 34). **Priority raised 2026-12-22 (user):** feature 34
goes first: NP-0 New File, NP-1 Add Target and NP-2 New Project, then NP-3 and NP-4 (all built, above). See its step table.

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

**Scheduled 2026-12-21: first in milestone 4, at the user's request.** Steps PY-0 to PY-4, and what is reused from
curvy, are in [feature-roadmap.md](feature-roadmap.md) feature 37. PY-0 to PY-4 (the
Python Console and the `codetools` module, [py-codetools-module.md](py-codetools-module.md)) were built 2026-12-23.

Planned: embedded Python, as in curvy (`D:\code\curvy`, see `docs/py_scripting_plan.md`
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

## Milestone 2: the Claude panel

A Claude chat panel in the right dock, on the Agent SDK. Plan: [ide-claude-panel-plan.md](ide-claude-panel-plan.md).
Before it: [ide-mcp-security.md](ide-mcp-security.md), since the panel sends everything through the same tools. Complete
(§1–§5 and the paths gate, 2026-12-15).

- C-0 spike (Agent SDK script against `codetools_mcp.exe`), C-1 sidecar and channel (bundled CPython, job object),
  C-2 panel, C-3 permissions and per-turn undo, C-4 context (`@file`, "Fix with Claude"), C-5 sessions and usage,
  C-6 Designer tools, C-7 slash commands.
- Status (2026-12-17): C-0 to C-5 done; C-4 (context chips, `@file`/`@symbol`, editor and debugger entry points, CLAUDE.md)
  and C-5 (conversations per folder, resume, model picker, usage kept) are tested and checked live (2026-12-17). C-6 (Designer
  tools, `designer_*`) built and tested 2026-12-19, tried live through the MCP pipe. C-7 (slash commands) open.

## Milestone 3: bob support

The bob language as a second project type. Plan: [ide-bob-plan.md](ide-bob-plan.md).

- B-0 `build::Backend` interface (CMake moved behind it, no behaviour change), B-1 editing (bob lexer in `lex`),
  B-2 build and run (`BobBackend`, bobc diagnostics in Problems), B-3 `bobc --serve` (diagnostics while typing,
  definition, hover), B-4 navigation and refactoring, B-5 bob views, B-6 debugging.
- B-0 to B-2 need nothing new from bobc beyond its diagnostics format; B-3 onwards needs bobc work.
- Status: B-0 built 2026-12-20 (the CMake build behind `build::Backend` / `CMakeBackend`, `detectBackend`;
  see "B-0 as built" in ide-bob-plan.md). B-1 built 2026-12-20 (bob lexer, highlighting, folding, lexer outline and
  breadcrumb; Ctrl+/ and auto-indent for every lexer language; see "B-1 as built"). B-2 built 2026-12-20 (bob.json5,
  `BobBackend` with modules in import order and up-to-date skipping, bobc problems with fix-its, Create bob.json5, run
  and QEMU for uefi; see "B-2 as built"). B-3, references and rename, and B-6 (debugging) followed by 2026-12-28; B-5 is open.

## C++ language features beyond clangd

Decided 2026-12-15: these come from our own libclang/LibTooling code, not clangd. What clangd gives (completion,
go to definition, references) is part of the "code navigation" item under Later; the list below is what clangd
doesn't give.

| Feature | Code | Status | Milestone |
|---|---|---|---|
| Project symbol index (Symbols view, headers, orphaned members) | `cpptools/projectindex.h` | Built | 1 (explorer) |
| Macro analysis (Macros tree, inactive-code fade, macro bodies) | `cpptools_analysis/macroanalysis.h` | Built | 1 (explorer Analysis view) |
| Template analysis and code size (instantiations, COFF/COMDAT per `.obj`) | `cpptools_analysis/templateanalysis.h`, `coffobj.h` | Built (card text and config selector still open) | 1 |
| Include analysis (include graph, unused includes) | `cpptools/includeanalysis.h` | Built | 1 |
| Delegate-binding checks for the Designer | `cpptools/delegatebindings.h` | Built | 1 |
| Struct layout and padding, CFG gutter ribbon | [nextgen-editor-plan.md](nextgen-editor-plan.md) Phases 1–2 | Planned | 4 |
| Memory ownership tracing in one file: where an allocation goes, whether it's freed | `bluesky/bluesky.md` §11; nextgen Phase 3 | Planned | 4 |
| Cross-file ownership tracing | `bluesky/bluesky.md` §12 | Planned | 4, after §11 |
| UML-style ownership flow (class → method → branch, raw vs. refcounted) | `bluesky/bluesky.md` §13 | Planned | 4, after §11 |
| What-if value tracing, symbolic loop stepping | `bluesky/bluesky.md` §14 | Idea (a spike exists for loop stepping) | Later |

Milestone 4, "C++ analysis views", is a proposal (2026-12-15), not yet decided: after milestone 1, alongside or
after the Claude panel. Its order follows nextgen-editor-plan.md (struct layout → CFG ribbon → ownership tracing).

**Proposed 2026-12-21; the language core has since been built (features 20 to 28), so the gaps named here are closed:** put a "C++ language core" milestone first and move the analysis views to
milestone 5. The editor still has no go to definition, find references, completion, hover, symbol search, find in files,
format document or quick fixes (the explorer has go to definition; the index already has typed references since CL-3a).
All of them run on the existing libclang session and project index. The full list, statuses, the proposed order and a
register of every next-gen idea with its viability are in [feature-roadmap.md](feature-roadmap.md).

## Later (after milestone 1)

*(2026-12-29: toolbars, the terminal, find in files, code navigation and git are built.)*

Docking and floating panes, toolbars docked at the top (designed 2026-12-22 as feature 39 in
[feature-roadmap.md](feature-roadmap.md): Standard, Build, Debug, Claude, and the Designer's bar moved there), a terminal pane (designed 2026-12-22 as feature 38 in
[feature-roadmap.md](feature-roadmap.md), with Claude's shell running in it), debugger data tips, deeper Designer integration, deleting
the VS glue. (Find in files and code navigation moved to the proposed C++ language core milestone, 2026-12-21:
[feature-roadmap.md](feature-roadmap.md) features 20–28. Git status moved to feature 35, git integration, the same
day.)
Visual Studio solutions (`.sln`/`.vcxproj`) as a project type: lower priority than CMake and bob, through the same
`build::Backend` (decided 2026-12-15). Ports to other platforms (decided 2026-12-15: Windows first).

## Open questions

1. The app's name and its executable name.
2. ~~Per-workspace state: in the folder (`.codetools/`) or under `%APPDATA%`.~~ Decided 2026-12-17: in the folder, with
   permissions kept outside it (I-2).
3. Whether to keep `DocumentTabs`' one-child-window-per-tab model. It was needed to host editors the
   way VS does; the IDE could put every editor in the frame's own view tree. That decision is
   foundational, so make it during I-0, not later. (Still open 2026-12-21. The unified `.h`/`.cpp` view and inline
   peek in feature-roadmap.md's ideas register depend on it, and the Linux/macOS ports require it: newui's ports
   have one native surface per window, and Wayland has no child windows. See feature-roadmap.md feature 36.)
