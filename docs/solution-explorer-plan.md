# C++ Solution Explorer: plan

**Status (2026-12-29): built** as the IDE's explorer (`extension/NativeEditControls/ProjectExplorer`), with the views Files, Symbols, Products and
Analysis. The parts about a Visual Studio tool window are superseded by the IDE ([ide-plan.md](ide-plan.md)). How it works today:
[design/editors-and-language.md](design/editors-and-language.md). The text below is the original plan.

Mockups: https://claude.ai/artifact/JmVrcJKpbHTxF2BGs2cAtr
(12 boards; source text in `bluesky/mockups/` is not mirrored, the artifact is the reference).
Source material: `next-gen-solution-explorer.docx` (an AI chat transcript; its code is not reliable and
was used for ideas only, not copied).

## What it is

A tool window, docked beside Visual Studio's own Solution Explorer, that understands C++ and CMake.
It is a newui tree hosted in a native HWND through the existing `HostServices` table, like the editors.
It has four views:

| View | Question |
|---|---|
| Files | Where does this live on disk? |
| Symbols | What is declared? |
| Products | What do we ship, and what goes into it? Build Time and Runtime, editable |
| Analysis | What does the compiler know? Sub-tabs: Includes, Macros, Templates |

Struct layout is not an explorer view. It is an editor hover panel (the existing cppviz plan, Phase 1).

## Decisions

1. **Flags source:** `compile_commands.json` (CCE-16 is the same work). Searched in `build-ninja`, `build`,
   `out/build/*`, configurable.
2. **Parser:** both libraries already exist. libclang through `cpptools` for cheap always-on work
   (symbols, includes). Clang LibTooling through a sibling of `cpptools_codegen` for real-AST work
   (preprocessor callbacks, template instantiations, record layouts). No LLVM rebuild is needed; the Debug
   `/MDd` install (`CPPCODETOOLS_LLVM_ROOT_DEBUG`) already resolves the CRT problem. This supersedes the
   "Phase 0" and the CRT-consistency risk in `nextgen-editor-plan.md`.
3. **Native Solution Explorer:** hidden by default, toggled by `CodeTools.explorer.hideNative`. It applies
   live. A recovery path always exists (explorer toolbar, View menu, options page).
4. **Name:** the third view is **Products**, not "Targets". Each product splits into **Build Time** and
   **Runtime**. The CMake term stays visible as a small label in details.
5. **Products are editable**, only where CMake lists things plainly. Every edit shows a diff first.
6. **CMake model comes from the CMake File API** (codemodel-v2), not from parsing CMakeLists. It gives
   targets, sources, link edges, compile groups and a backtrace to the creating CMakeLists line, and it
   works with the Visual Studio generator, which writes no `compile_commands.json`.
7. **Options page:** settings live under a `codetools++` parent with General, C++ Editor, Solution
   Explorer and Designer pages. The inventory (board 8) lists 24 candidate settings; ten are hardcoded
   today with file:line references.

### Open, with my default

- Key naming: nested (`CodeTools.explorer.hideNative`). `CodeTools.cppExtensions` stays flat unless you
  want it renamed.
- Whether the Solution Explorer page merges into the C++ Editor page. Default: separate page.
- Macro stepping: per use first; a whole-file "all expansions" mode only if wanted.
- Reconfigure-after-edit checkbox default (mockup: ticked).

## Phase 0: settings foundation

Independent of everything else, and visible immediately.
1. `OptionsStorage.cs`: forward every `CodeTools.*` change to `NativeEditControl_SettingChanged` instead of
   the one-name whitelist (`settingsNames`).
2. `CodeToolsSettings.registration.json`: one entry per setting; nested category per page.
3. Native side: one settings store (key to typed value, change observers), read on the edit thread.
4. Move the hardcoded constants in the inventory behind it, keeping today's values as defaults:
   `HighlightController.h:169` (50 and 600 ms), `CppEditor.cpp:293` (word wrap), `IssuePeek.h:18` (tab
   width), `FindReplaceController.h:77` (minimap width), `Workspace.h:56,57,80,85`, `SelectionOverlay.h:34`.
   Sizes stay DIP. Constants stay inside their owning class per the project rule; the setting overrides them.
5. Tests: store/observer unit tests. Live check: change a delay in Options, see it apply without restart.

## Phase 1: project model (no UI)

New std-plus-`lex` library `cmakemodel` (no Clang):
1. File API client: write the query files, run configure, read the reply index and codemodel-v2 into plain
   structs: `Product` (name, kind, artifacts), build-time inputs (sources, headers, generated, compile
   flags, static libs folded in, build tools), runtime needs (DLLs, resource copies, `install()` rules),
   each carrying `{file, line, command}` from the backtrace graph. Uses the JSON parser in `lex`.
2. Classification: Applications, Libraries, Tests, Tools. OBJECT/INTERFACE/imported targets appear only as
   inputs, labeled with their other users.
3. Runtime half is the hard part. The File API exposes `install()` rules but not custom-command contents
   (such as `cpptools_copy_libclang_dll`). Recognise known patterns by reading the command from the
   CMakeLists; anything unrecognised is "unclear", never guessed.
4. `compile_commands.json` reader (CCE-16), exposing flags per file.
5. Tests: fixture reply directories generated from this repo's own build, plus small hand-written cases
   (glob, variable list, foreach).

## Phase 2: project index and the Designer picker

1. `cpptools::ProjectIndex` (or a sibling): file list plus flags in, symbols and include edges out. Worker
   pool, results cached on disk keyed by modification time, incremental update on save. Reuse
   `HighlightController`'s generation-stamped stale-result pattern. Public header Clang-opaque, like
   `cpptools_codegen`.
2. Queries: `findClasses()`, `symbolsIn(file)`, `includers(file)`, `referenceCount(usr)`.
3. First consumer: the Designer's "attach to an existing controller" picker (KG-10 is this gap).
4. Tests in `cpptools_tests`.

## Phase 3: host plumbing and the tool window

1. New `HostServices` members (append-only table): workspace roots, project/solution events, build
   configuration changes, `openDocumentAt(path, line, col)`. All asynchronous per `extension/CLAUDE.md`
   (nothing the edit thread needs from VS may be a synchronous call). `openDocumentAt` is the same call
   already on the testharness "ideas left" list; build it once.
2. VSIX: tool window hosting the native HWND, docked into the Solution Explorer tab group. Read workspace
   roots for both `.sln` and Open Folder mode.
3. `hideNative` setting: closes the native frame on solution/folder open; recovery path always available.
4. Live check of the Debug build in the experimental hive (F5 only; command-line msbuild does not deploy).

## Phase 4: explorer UI (newui)

Built from `.newui` resources (`Bundle::loadDialog`, `findView`), not hand-built views. Colors via
`UIColorRole`. Icons from the existing 82 cpp SVGs (CCE-28/29). Sizes via `DisplayValue`.
1. Shared tree view with mode switch, filter box, chips, status footer, root bar.
2. **Files:** root bar (name, full path, Root menu), disk tree, product badges, "not built" flag for source
   files no product compiles, Size and Lines columns with folder totals. Lines come from the `lex`
   lexer (code, comment, blank), computed on a worker and cached by modification time.
3. **Symbols:** namespace, class, member tree from the index; "unreferenced" dimming and chip.
4. **States:** indexing progress, no `compile_commands.json` banner, native-hidden banner (board 9).
5. Real-pixel paint tests for the custom-painted pieces, then a live check by you. Nothing is Done until
   you confirm it on screen.

## Phase 5: Products view, read then write

1. **Read-only first:** Applications/Libraries/Tests/Tools tree, Build Time and Runtime sections, jump to
   CMakeLists line from any node, "used by" for shared inputs, config switch (Debug/Release).
2. **CMake lossless lexer and command parser** in `lex` (same shape as the JSON5 one: tokens keep
   whitespace and comments, so edits preserve formatting).
3. **Editability classifier** per node: literal argument (edit in place); `set()` variable (edit where
   defined, note other users); `file(GLOB)` (create the file, offer `CONFIGURE_DEPENDS`); loop or function
   generated (read-only, jump to the line). Shown as a lock icon plus a reason.
4. **Operations:** add or remove a source, add a link dependency (PUBLIC/PRIVATE/INTERFACE), include
   directory, definition, deployment file, rename product, and drag a file onto a product.
5. **Edit flow** (board 10): diff preview dialog, optional create-file, then write through the existing
   document edit service (open buffers update, undo works). Reconfigure runs only if ticked in the dialog.
   No git commits.
6. Files-view tie-in: "Add to product…" on a not-built file; rename or move offers to update the CMake
   entry in the same diff.
7. Tests: classifier cases, round-trip lexer tests (parse then print equals input), edit tests against the
   fixtures.

## Phase 6: Analysis

1. **Includes:** transitive impact ranking and prune suggestions from the include graph (libclang
   inclusions are enough). Detail card, threshold setting.
2. **Macros:** preprocessor callbacks in a LibTooling sibling library; per-use expansion steps, inactive
   `#if` regions, double-evaluated-argument warning. Editor hover shares the data.
3. **Templates:** `ClassTemplateSpecializationDecl` instantiation lists (needs no build). Code-size
   estimates need COMDAT sizes from the .obj files, so they need a built configuration; spike first.
4. **Struct layout hover** (editor, not explorer): reuse cppviz Phase 1 with `getASTRecordLayout`; the
   panel pattern is `MinimapStrip`. Update `nextgen-editor-plan.md` accordingly.

## Phase 7: tags

1. Derived tags (deterministic, computed in the index pass, never stored): `test`, `generated`,
   `third-party`, `header-only`, `not built`, `win32`, `ui`, `clang-dependent`, `entry-point`, `threaded`,
   `public-api`, `todo`, `deprecated`, `reflected`, `high-impact`, `large`. Each rule toggleable.
2. User tags, saved to `.codetools/tags.json` (committed, follows renames and moves made through the
   tool).
3. UI: chips, `tag:` search, Group by (Folder, Product, Tag) in Files, Promote and Hide rule on derived
   tags.
4. Semantic (LLM-suggested) tags: not in v1; opt-in suggestions only if added later.

## Backlog

Dependency "infinity canvas", C++20 module view, concept satisfaction matrix, dead-code dimming beyond the
unreferenced chip, whole-file macro expansion mode, include-fix suggestions that edit sources.

## Order and dependencies

Phase 0 and Phase 1 are independent and can run first. Phase 2 needs Phase 1's flags. Phase 4 needs 2 and
3. Phase 5 read-only needs 1 and 4; its write half needs the lexer and the edit service. Phases 6 and 7
come after 4. The Designer picker (Phase 2, item 3) is the first user-visible payoff and does not wait for
the tool window.

## Verification

Unit tests per library (fixtures from this repo's own build). Real-pixel paint tests for custom-painted
views. A live check by you for every phase before it is called Done, in the experimental hive for the
tool window. The tracker (`bluesky/project-tracker.xlsx`) gets an `SE-` series; status follows the existing
meaning (Done = built, tested and user-confirmed).

## Corrections to older docs

- `nextgen-editor-plan.md` says no LibTooling code exists and proposes rebuilding LLVM with clang. Both
  are stale: `cpptools_codegen` links `clangTooling` and `clangASTMatchers`, with a Debug install under
  `CPPCODETOOLS_LLVM_ROOT_DEBUG`. Its Phase 0 and CRT-consistency risk no longer apply.
- The memory note `project_solution_explorer_extension_idea` is superseded by this plan.
