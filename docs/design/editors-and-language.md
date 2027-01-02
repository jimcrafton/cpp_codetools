# Editors and language features

The editors are in `extension/NativeEditControls/`; what connects them to a language is in `ide/`.

## The text editor

`CppEditor` wraps newui's `TextFoldingControl`. Around it are separate controllers: `HighlightController` (colors, folds, squiggles),
`CompletionController` (the list and signature help), `FindReplaceController`, `EditorStatusBar`, `MinimapStrip` and `IssuePeek`.
The text itself is a piece tree in newui; `snapshot()` is cheap and can be read on a worker.

### Two passes

| Pass | Work | When |
|---|---|---|
| 1. Lexical | `lex` colors the text and finds folds and bad tokens | After `editor.highlightDelayMs` (50) without typing |
| 2. Semantic | libclang reparses: diagnostics, names by meaning, inactive code | After `editor.diagnosticsDelayMs` (600) |

Both run on workers over a snapshot. When a result arrives for older text, ranges before the edit stay, ranges after it move, and
those touching it are dropped (`shiftRangesThroughEdit`). Problems on the line being typed wait until the caret leaves it, the file
is saved, or typing pauses.

Marks live in named layers, so each source replaces only its own: libclang, each build preset, find matches, conflicts.

Names colored by meaning come from a walk over libclang's cursors, not `clang_annotateTokens`, which is slower on whole files and gets
macro arguments wrong. They are stored as compact runs beside the lexer's and drawn over them.

### Large files

By default files over 8 MB get no analysis and files over 64 MB no colors or folds. A line above the text says so and can turn it back
on. The measurements and techniques are in [large-files.md](../large-files.md). The rule for new code: don't copy the whole text to look
at a few lines of it.

### Compile flags

The selected preset's build folder is given to `cpptools::setProjectCompileDatabase`. `WorkspaceInfo::compileFlagsFor` adds the include
folders and definitions CMake's File API reports for the file's target. Without real flags only syntax errors are shown, because a missing
include would make correct code look wrong (`DiagnosticFilter`).

### Completion

Each recently used C++ file (2 by default) has a `CompletionUnit`: its own translation unit and worker, with libclang's completion
cache on. That cache makes reparses several times slower, which is why it is kept out of the diagnostics session. Until the unit is ready
the first question is answered by the normal session. The unit is refreshed when typing is idle.

## LanguageController

`ide/LanguageController.h` is the interface between the IDE and a language. The base class follows the tabs, handles hover, Ctrl+click
and completion timing, and checks that an answer still fits the text. A subclass answers questions:

- `goToDefinition`, `references`, `prepareRename`, `rename`, `outline`, `workspaceSymbols`
- `requestCompletions`, `triggersCompletion`, `pointerRested`, `linkAsked`

Answers are plain data (`SymbolQueries.h`) and come back later on the UI thread. `LanguageCommandsController` sends the Edit commands to
the language of the selected tab.

| Subclass | Answers from |
|---|---|
| `CppLanguageController` | The open file's `cpptools::Session`, then the project index |
| `BobLanguageController` | `BobService`, one analysis shared by all tabs |

**bob** runs in the IDE's process (`build::BobAnalysis`, bob's own front end) or as `bobc --serve` (`build/bobserve.h`). Both are behind
one interface. The separate process can be chosen in Options and is the fallback after crashes. See
[ide-bob-plan.md](../ide-bob-plan.md).

## The project index

`ProjectExplorer` indexes the open folder with `cpptools::ProjectIndex` and caches the result on disk. A file is parsed again when it, a
header it uses, or its flags change. Unsaved text comes from `WorkspaceInfo::unsavedTexts()`, so the Symbols view follows typing.

It serves the Symbols and Analysis views, Find References, Rename, Go to Symbol, class diagrams and the checks after a class edit.

Each worker parses its files through one `detail::IndexSession` (`src/clangunit.h`), which leaves out the function bodies of headers: STL
and Windows ones always, other headers' after the first time in the session. The file being indexed always keeps its bodies, and project
headers are indexed as files of their own, so references inside their inline functions and templates are found there.

- A session belongs to one thread and has its own `CXIndex`. Sharing one between threads crashes libclang.
- libclang only remembers headers with an include guard or `#pragma once`; others are parsed with their bodies every time.
- A file with a fatal error (a missing `#include`) is parsed a second time in full, because a session reports nothing after one.
- A file with unsaved text is parsed in full: libclang frees the text before the session's result can be read.

Times are in [benchmarks.md](../benchmarks.md), "Index without header bodies".

## Edits and undo

All edits made by a feature go through one of two services.

**`DocumentEditService`** finds the live text of a file: an open editor, else the file on disk. A read returns the text with a version. An
edit names the version it was planned on and fails with `VersionMismatch` if the text moved. A group of files is applied as a whole or
not at all.

**`ClassEdits`** makes one edit out of changes to several files, with one undo step ("Undo Last Class Edit"). Despite its name it is
also what Rename, Replace in Files and script runs use.

1. A planner (`cpptools_codegen`, or a `ClassEditBackend`) works out the byte edits.
2. They are applied to editors. Closed files are opened in background tabs, or hidden buffers past the first few. Nothing is saved.
3. Checks run on a worker over an `IndexSnapshot` and the new texts, and report new errors as diagnostics. They don't undo anything.
4. Undo restores each file that still has the text the edit left. A file changed since is left alone, and the undo says which.

This is why there are no "are you sure" questions for refactoring: the result is visible and can be taken back.

## Class diagrams

`ClassDiagramModel` joins a `.ctdiagram` document (which classes, their positions and folded sections) with the live class model.
`ClassDiagramCanvas` draws it and handles input. An edit there becomes a class edit in the code, and the diagram redraws from the
changed code. `ClassEditBackend` is the language's side, with C++ and bob versions. The design and the reasons for the notation are in
[class-view-plan.md](../class-view-plan.md).

## The Designer

`DesignerEditor` edits a `.newui` file as a real tree of newui views.

- `ViewDesignerModel` and `ViewDesignerController` hold the document, the selection and undo.
- Property rows come from newui's reflection data. A new newui property therefore appears without Designer code, though it may want a
  `PropertyEditor` of its own.
- Wiring an event writes a handler into the controller's header with `cpptools_codegen` (`ControllerWiringAction`, `delegatewiring.h`),
  through the document edit service.

## The project explorer

`ProjectExplorer` has four views over shared data: Files, Symbols, Products, Analysis. `ProjectModel` describes what Products shows and
what its "+" can add, in no build system's terms; `CMakeProjectModel` and `BobProjectModel` in `ide/` implement it. The original design is
[solution-explorer-plan.md](../solution-explorer-plan.md).
