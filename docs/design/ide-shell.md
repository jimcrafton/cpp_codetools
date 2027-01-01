# The IDE shell

Everything here is in `ide/`. The entry point is `ide/main.cpp`; the main window's views come from `ide/Resources/codetools.newui`.

## Start-up

1. `main` reads the arguments, creates the `newui::Frame` and loads `codetools.newui` into it.
2. It gives the frame an `IdeWindowController`, the **composition root**. Nothing else knows about every part.
3. When the window exists, `frameDidLoad()` creates the controllers with `root.createOwned<...>()`, fills in the `IdeContext`, and calls
   each controller's `bind(context, ...)`.
4. Panels are added to the docks in `bind()`, in order. Then the docks are built and the saved layout is applied.
5. The last folder, or the one on the command line, is opened.

`IdeContext` is a small struct of pointers (frame, docks, commands, documents, output, hosts, status text) that owns nothing.
Anything else a controller needs is passed to its `bind()` by name, so its dependencies can be read in one place:
`IdeWindowController.cpp`.

## Controllers

A feature is a `newui::Controller` owned by the root view. It keeps its state, its wiring and its commands.

| Area | Controllers |
|---|---|
| Shell | `CommandsController`, `DocumentsController`, `ExplorerController`, `OutputController`, `ToolbarsController`, `WorkspaceController`, `QuickPickController` |
| Language | `CppLanguageController`, `BobLanguageController`, `LanguageCommandsController`, `ReferencesController`, `GoToController`, `FindInFilesController`, `FormatController`, `BobClassesController` |
| Build and run | `BuildController`, `RunController`, `DebuggerController`, `ProgramUsageController` (`ide/profile/`: the Performance panel), `ProfileController` (Debug > Profile, and the kept profiles; the tab is `ProfileView`), `ProfileCodeController` (which template a function is of, its loops, where its lines are now), `ProfileHeatController` (its heat in the editors) |
| Creating | `NewFileController`, `NewProjectController`, `AddTargetController` |
| Git (`ide/git/`) | `GitController` (status), then one each for changes, diffs, editor marks, history, branches, conflicts, merges, the repository view and SSH keys |
| Remote hosts (`ide/remote/`) | `HostsController` (the connection), `HostWorkController` (push, run on the host, the backend that builds there), `HostFolderController` (a folder that is on the host: its copy here), `HostConflictController` (its conflicts, in the merge editor) |
| Designer | `DesignerCommandsController` |
| Automation | `McpController`, `ClaudeController`, `ScriptingController`, `TerminalController`, and the host controllers in `ide/hosts/` |

Views are separate: `ChangesPanel`, `HistoryView`, `ClaudePanel` and so on derive from `newui::SubView` and load their own `.newui`
file. A class whose state views show is a `newui::Model` (`GitModel`, `ReferencesModel`, `TerminalModel`) and fires `onChanged`.
Logic that needs neither is plain code, which `ide_tests` can compile in directly: `RunTarget`, `FuzzyMatcher`, `TextEdits`, `DiffText`,
`CommandMatch`.

## Commands

`Command` (`CommandsController.h`) is an id, a `run` function, an optional `enabled` and `checked`, an optional key or two-key chord,
an icon and a tooltip. Everything the user can start goes through one.

- **Menus** are written in `codetools.newui` and bound to ids by the `kMenuBindings` table in `IdeWindowController.cpp`. A path or
  id that doesn't exist is reported, not ignored.
- **Titles** come from the menu item, so a command's name is written once. A command without a menu item needs `setLabel()` to
  appear in the palette.
- **Toolbars** are data (`ToolbarSpec`) whose items name command ids.
- **MCP** may run a command at the standard policy only when it is wrapped in `mcpSafe(...)`. `userOnly(...)` keeps it from MCP at
  every policy. The default is not safe; mark one safe only if it can't delete, discard, change settings or open a dialog.
- After a change that `enabled()` or `checked()` reads, call `invalidate()`. Calls in one turn of the run loop become one refresh.

## Documents

`DocumentsController` opens, saves and closes files through `CodeToolsVsix::DocumentTabs`. Each tab hosts a `NativeEditor`, in a
child window with its own `RootView`:

| Editor | Files |
|---|---|
| `CppEditor` | Every text file; its `FileKind` picks the language (C++, bob, CMake, Python or plain) |
| `DesignerEditor` | `.newui` |
| `ClassDiagramEditor` | `.ctdiagram` |
| `ProfileEditor` (`ide/profile/`) | `.ctprofile` |

`ProfileView` is what a profile's tab holds. `ProfileModel` has the profile, the selected time and the picked function, and every part shows it: the
lists and the tree, and four views that draw themselves, `ProfileTimeline`, `FlameCanvas`, `CodeMapCanvas` and `CallBands`. Where those put things is worked out in
`ProfileLayout`, which draws nothing, so tests check it. The timeline and the flame graph answer `onQueryContentSize`, so their `ScrollView` keeps them as
large as its visible part and they draw only the rows in it. The code map fills its pane; its files (`ProfileModel::mapFiles`) are found only while it
is shown (`setMapShown`), and its boxes only when it is painted.

`ProfileHeatController` puts the numbers of the profile that was in front last beside the code: marks in the margin (`TextFoldingController::setHeatMarks`)
and in the overview strip (`CppEditor::setHeatTicks`). It polls the tabs like `GitEditorController`, and counts on a thread, with `costOf` over a snapshot
of the text. Which profile that is comes from `ProfileCodeController`, which also gives `ProfileModel` the templates, the hot loops and the code map's files, answers
`CppLanguageController::onDescribing` with what a declaration cost, and opens a profile's lines (`DocumentsController::onOpenProfiled`). The counting is in
`ProfileCode`. Which marks a file gets and what their tooltip says is in `ProfileHeat`, which needs no window.

What Claude and Python read of a profile is made by `ProfileReport`, also without a window, from the file and not from a tab. `ProfileHostController` finds the
file, hands it the editors' texts, and runs it on a thread.

Diff, history and merge views are tabs too. A *hidden buffer* is an editor without a tab: an edit that touches many closed files
keeps the extra ones there, unsaved, until the user saves or reviews them.

## Panels and docking

Docking is newui's `DockController`. A panel is added by id (`"build"`, `"problems"`, `"claude"`, ...) and shown with
`docks->showPanel(id)`. The `.newui` file supplies the areas by name: `leftSplitter`, `leftArea`, `leftAreaBody`, and the same for the
other sides.

## State on disk

| Where | What | Code |
|---|---|---|
| `%APPDATA%\codetools++\settings.json5` | The user's settings; watched and reloaded when it changes | `SettingsFile`, `Settings`, `OptionsCatalog` |
| `%APPDATA%\codetools++\templates\` | The user's own project templates | `ProjectTemplates` |
| `%LOCALAPPDATA%\codetools\session.json5` | Window, recent folders, folders MCP may open | `Session` |
| `<folder>\.codetools\workspace.json5` | Docks, tabs, preset, target, launch settings | `Workspace` |
| `<folder>\.codetools\scripts\` | The project's Python scripts | `ScriptingController` |
| `<folder>\.codetools\classview.json5` | The project's relationship rules for the class view | `classmodel/rules.h` |
| `%LOCALAPPDATA%\codetools\workspaces\<key>\private.json5` | Everything about a folder that grants a permission, and other private state | `Workspace` |
| `%LOCALAPPDATA%\codetools\devenv.txt` | The captured Visual Studio environment | `build/devenv.h` |
| `%LOCALAPPDATA%\codetools++\index\` | The project index cache, one file per folder | `ProjectExplorer` |

**Permissions never live in the project folder.** `.codetools\` can arrive with a cloned repository, so approval keys found there are
ignored and reported in Output.

### Settings

`Settings.h` declares every key with its default (`CodeTools.editor.wordWrap`, `"false"`). In the file the prefix is dropped and the
dots become nested objects: `{ editor: { wordWrap: true } }`. `OptionsCatalog` adds the title, description, type and limits, and the
Options dialog is built from it. Only values that differ from the default are written. A file that doesn't parse changes nothing and is
never overwritten.

## Look and theme

Colors in `.newui` files are given as roles (`backgroundRole`, `textRole`, `borderRole`), which are read again when Windows switches
between light and dark. A color literal, or a role's name used as a color, is read once and stays wrong after a switch.
Editor colors are described in [fonts-and-colors.md](../fonts-and-colors.md).

### Tooltips

A view that draws its own parts says things about them with a `CodeToolsVsix::HoverTooltip`: `createOwned<HoverTooltip>()` in the
constructor, then `show(view, screenPoint, text)` and `hide()`. Its window is a newui `PopupTool` that Windows looks through for the mouse, so
it never takes a click or the focus. Nothing tells a view that its tab was hidden or that a dialog came up, and then no mouse-leave comes. Hiding on
leave is enough for most views; `CppEditor::showTooltip` and `ProfileTip` also watch the pointer with a timer. GUI tests read it with `App::tooltipText()`.

## Shutdown

`frameShouldClose` asks about unsaved edits, one question for all files. Then controllers get `shutdown()`: they stop workers, end
child processes and leave the pipe. Destruction follows the ownership tree. Work that could still arrive is stopped in
`beforeDestruction()`, before any member goes away.
