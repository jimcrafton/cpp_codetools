# cpp_codetools — Feature Roadmap

*Drafted 2026-12-17. Updated 2026-12-21 against every plan in `docs/` and `bluesky/`, the research transcripts
(`docs/*.docx`) and the code as of commit b258072 ("B2 done"). Status refreshed 2026-12-29 against the code as of
commit 2ef46e5 ("GUI tests: the Build menu's installer entries"): "Where we are" below, the status of features 34–39 in
their headings, and a status note above "Proposed sequencing".*

Companion docs: `ide-plan.md` (the IDE's milestones), `storage-and-caching.md` (caches), `nextgen-editor-plan.md`
(struct layout, CFG ribbon, ownership tracing), `bluesky/bluesky.md` (feasibility of the visualization ideas),
`class-view-plan.md`, `ide-bob-plan.md`, `ide-claude-panel-plan.md`, `debugger-plan.md`, `msi-tool-plan.md` (feature 40),
`remote-host-plan.md` (feature 41), `profiler-plan.md` (feature 42).

## Thesis

Most C++ IDEs already run on Clang. Developers' frustration is less about missing features and more about tools that
are **slow, opaque, and noisy**: typing lag, re-indexing, squiggles with no explanation, unreadable template errors,
invisible macros. cpp_codetools should win on **responsiveness and transparency**, using libclang and Clang's C++
libraries directly for all language analysis.

## Where we are (2026-12-29)

**Built since 2026-12-21** (each with an "as built" section below or in `ide-plan.md`):

| Area | What | Features |
|---|---|---|
| C++ language basics | F12, Ctrl+click, Switch Header/Source (Alt+O); find references with the kind filter; rename (F2); completion and signature help (52 ms median after an edit); hover with size, alignment, offsets and constant values; go to symbol / file; find in files with Replace all; names colored by meaning; Format Document / Selection / on save; quick fixes with the light bulb and "Fix all" | 20–28, 14 |
| bob | The same navigation, rename, hover and names by meaning through `bobc --serve`; source debugging with breakpoints (B-6) | B-3 to B-6 |
| Creating things | New File, Add Target, New Project with templates (incl. shared libraries and bob), MCP and Python | 34 (NP-0 to NP-4) |
| Scripting | Embedded Python; host interfaces shared with MCP; events, scripts menu; Designer and debugger bindings | 37 (PY-0 to PY-4) |
| Terminal | ConPTY terminal panel with tabs, profiles, links, find; Claude's shell in it | 38 (TM-0 to TM-3) |
| Toolbars | Standard, Build, Debug, Designer and Claude toolbars; View → Toolbars, kept layout, overflow | 39 (TB-0 to TB-4) |
| Git | Status, change bars, diff tab, Changes panel, blame, branches, push/pull, commit message; conflicts in the editor, three-way merge editor, History tab with branch graph, file history | 35a, 35b, 35c |
| Large files | Typing 3–6 ms a key up to 50 MB; opening 2 MB in 0.8 s (VS Code 1.4 s); lowest memory of the three editors compared ([large-files.md](large-files.md)) | 1 |
| Ports | newui's `cpptools` branch merged into its main line with the Linux and macOS ports (2026-12-27) | 36, step 1 |
| Installer | MSI through `winstaller`, with a settings dialog; codetools packs itself. Inno Setup, zip and signing not started | 40 |
| Run and debug | From the Products tab | — |

**Biggest gaps now:**

1. **Project index cost** (feature 8): a third less since 2027-01-02, when it stopped parsing header bodies; what is left is
   mostly reading the headers' declarations, again for every file. Next: the two-tier index, and a memory cap.
2. **No numbers on LLVM.** `run_bench.ps1` takes an LLVM tree, but `benchmarks.md` has results for this repo only. Index
   cost and completion latency on LLVM decide whether "pro-level projects" holds.
3. **clang-tidy and the Static Analyzer** (features 6, 7): nothing links `clangTidy` or the analyzer yet. The pieces they
   feed are built (Problems rows with fixes, the light bulb, Fix all, the MCP and Python problem lists).
4. **Debugger UI** (`debugger-plan.md`): the engine has conditional, hit-count and data breakpoints, memory, registers,
   disassembly, threads and modules, but the IDE has no UI for them; no data tips, run to cursor, set next statement,
   value editing or inline values. Windows only.
5. **Analysis views** (M5): class layout (12), "why is this red?" (2), readable diagnostics (3) not started.

**The C++ basics as of 2026-12-21**, before features 20–28:

| Have | Where |
|---|---|
| Lexical highlighting, folds, squiggles for bad tokens: the whole document, re-lexed on a worker after each edit | `CppHighlight`, `HighlightController`, `lex` |
| libclang diagnostics from a persistent session with a precompiled preamble and `clang_reparseTranslationUnit` | `cpptools::Session` (`parser.cpp`), tracker CCE-17 |
| Real compile flags from the selected preset's `compile_commands.json` | `compileflags.cpp`, I-4, CCE-16 |
| Build errors marked in the editors next to libclang's | I-4 |
| Project index: symbols, members, declaration extents, **typed references** (read, write, call, names a type) | `projectindex.cpp`, CL-0, CL-3a |
| Rename, class edits across files with one undo step | CppEditor, CL-3a to CL-3d |
| Macro analysis, inactive-code fade, template instantiations, COFF/COMDAT code size, include graph with header impact and prune hints | `cpptools_analysis`, `includeanalysis.h` |
| `clangFormat` linked (used to format generated code) | `src/codegen/memberedits.cpp` |

**What a user expects first** was missing from the editor when this was written. Features 20–28 below have all been built since
(2026-12-28), including the size, alignment and constant values in hover (23) and bob's names by meaning (26).

### Corrections to the 2026-12-17 draft

- Feature 1 said lexical highlighting "stays on the existing incremental CRTP lexer + `HighlightCache`". There is no
  `HighlightCache`; `lex::SyntaxHighlighter` is the incremental highlighter (per-line states, lazy re-lex, stops when
  states match), but the editor builds a new one over the whole document on each pass (HighlightController,
  `appendStyleRanges`). Keeping one per document is tracker CCE-11, to do only if the benchmarks say so
  ([benchmarks.md](benchmarks.md)).
- Feature 1 said to add Clang `PrecompiledPreamble` through libtooling. libclang's session already keeps a preamble
  (CCE-17). Semantic tokens can come from that same session (`clang_annotateTokens`, cursor kinds), so feature 1 does
  not need libtooling. Use libtooling's preamble only if a libtooling-only feature needs a fast reparse.
  (As built, 2026-12-28: a cursor walk, not `clang_annotateTokens`, which is slower on whole files and gets names in
  macro arguments wrong; see feature 26.)
- Several features are partly or fully built; the status column below says which.

## Features

Status: **Built**, **Partly built** (what is left is named), **Planned** (a plan doc exists), **New** (this doc only).

### Language basics (new 2026-12-21; table stakes)

All on the existing libclang session and project index. No new dependency.

| # | Feature | How | Status |
|---|---|---|---|
| 20 | Go to definition / declaration (F12, Ctrl+click), switch header/source | `clang_getCursorDefinition` on the open session; the index for other files; declaration extents (CL-3a) pair `.h`/`.cpp` | **Built** for C++ and bob: F12, Ctrl+click (2026-12-28); Switch Header/Source (Alt+O, 2026-12-28) for C++, see "Names by meaning, Ctrl+click and Switch Header/Source as built" |
| 21 | Find references in the editor (Shift+F12), with the kind filter | `ProjectIndex::referencesTo(usr)` (CL-3a) + a results panel; this is most of feature 10 | **Built** 2026-12-27 for C++ and bob, see "Find references and rename as built" |
| 21b | Rename in the editor (F2) | An inline box over the name; ClassEdits' one undo step over all files | **Built** 2026-12-27 for C++ and bob, same section |
| 22 | Code completion and signature help | `clang_codeCompleteAt` on a **separate completion translation unit** per active editor, with `CacheCompletionResults`, refreshed when idle; not on the diagnostics session (benchmark baseline, below) | **Built** 2026-12-24: `cpptools::CompletionSession` on a worker per file (`CompletionUnit.h`, the last 2 files kept, an option), signature help on `(` and `,`. Median 52 ms after an edit ([benchmarks.md](benchmarks.md)) |
| 23 | Hover info: type, doc comment, size/alignment, constant value | cursor type + `clang_Cursor_getRawCommentText`; folds in feature 14 | **Built** 2026-12-28 for C++: size and alignment of a type, offset and size of a field (bits for a bit-field), the value of an enumerator and of a constant (hex too for integers); nothing for incomplete or dependent types. bob shows what its own hover says, which has no sizes or offsets |
| 24 | Go to symbol in file / workspace (Ctrl+Shift+O / Ctrl+T) | the outline and the index | **Built** 2026-12-27 for C++ and bob, with Go to File (Ctrl+P), see "Go to symbol and find in files as built" |
| 25 | Find in files | A search on a worker into the References panel; editable multibuffer (CCE-24) later | **Built** 2026-12-27 with Replace all, same section |
| 26 | Semantic highlighting | Feature 1's overlay | **Built** 2026-12-28 for C++ and bob, same section as 20 |
| 27 | Format document / selection / on save | `clangFormat`, already linked; `.clang-format` wins | **Built** 2026-12-28, see "Format document and quick fixes as built" |
| 28 | Quick fixes from diagnostics (Ctrl+.) | `clang_getDiagnosticFixIt`; bob's fix-its (B-2) use the same UI | **Built** 2026-12-28, same section |

### 34. New Project, New File, Add Target — **Built** (NP-0 to NP-4, 2026-12-22 to 2026-12-24)

**Priority (user, 2026-12-22):** using the IDE day to day, not being able to create things is a gap felt at once. 34 now
comes first, ahead of Python scripting (see "Proposed sequencing"), in the step order below. The smallest, most-used
piece goes first.

| Step | Content | Why this order |
|---|---|---|
| NP-0 New File | Ctrl+N and File → New File: name, folder (default: the active document's), kind (`.cpp`/`.h` pair, `.h`, `.cpp`, `.newui`, `.json5`, `.md`, plain). Explorer context menu "New File…" / "New Folder…" on a folder. A source file is offered "Add to target: <target>" (the target that already holds files in that folder, chosen in the dialog), through the CMake edit service (`cmake_add_source`). Opens the file. | Used every day; everything it needs exists (the CMake edit service, the explorer) |
| NP-1 Add Target (built 2026-12-22 as a "+" on the Products view's rows instead of a menu and dialog, see `ide-plan.md`) | Project → Add Target: executable, static library, shared library, GoogleTest; name, folder, sources, link to existing targets. The CMake edit service's planned `add_executable` / `add_library` writer, placed after the last target in the chosen `CMakeLists.txt` (or a new `add_subdirectory`). For a bob folder, a new entry in `bob.json5`. Reconfigures. | New Project's first target uses it |
| NP-2 New Project (built 2026-12-22 with the console app, static library and bob program templates; own templates come from the user settings folder only, see `ide-plan.md`) | File → New Project with the templates below, the dialog, opening the new folder and configuring it | Needs NP-1 |
| NP-3 More templates (built 2026-12-23, with the Tools and Directories options; see `ide-plan.md`) | Shared library and the DLL host program, bob templates, C++ app + bob DLL, newui app, the dependency choice (local checkout or fetch) | Each a template folder plus checks |
| NP-4 Claude and Python (built 2026-12-24, see `ide-plan.md`) | MCP tools `new_file`, `add_target`, `new_project`, `project_templates`, and the same calls in the `codetools` module, on one host the dialogs use too (`CreateHost`) | `edit_document` on a path that doesn't exist never created a file: it failed with "no such file", and now names `new_file` |

Today the IDE only opens a folder that already holds a project: no New Project, no New File (`build.createBobProject`
only drafts a `bob.json5` from `.bob` files already there; the CMake edit service edits existing files; Add class
needs an existing target).

- **New Project** (File → New Project): template, name, empty folder. Writes `CMakeLists.txt`, `CMakePresets.json`
  (the shape the preset picker reads), `src/main.cpp`, `.clang-format`, `.gitignore`; opens the folder and configures.
- **Templates:** console app, static library, shared library (DLL), newui app, bob project; each can add a GoogleTest
  target (feeds feature 32).
- **Shared libraries (DLLs), C++ and bob.** Building them already works: CMake `add_library(... SHARED)` (the File API
  model knows `SharedLibrary`), and bob.json5's `dll` (C-interface DLL + `.lib` + `.h`) and `bobdll` kinds (B-2).
  Missing are the templates and a way to run one:
  - **C++ shared library template:** an export header from CMake's `GenerateExportHeader` (dllexport/dllimport handled),
    a small console app that uses the library and is the default to run, a post-build copy of the DLL next to the exe
    (`$<TARGET_RUNTIME_DLLS>`), optional GoogleTest target.
  - **bob templates:** a `dll` library with a bob program that calls it; the same for `bobdll`.
  - **C++ app + bob DLL:** a CMake project that compiles the bob code with `bobc --dll` as a custom command and links
    the result as an imported library (the bob plan: CMake wins when both are present, bob sources keep bob editing).
  - **Host program in Launch Settings** (debugger track): today a DLL target selected for F5 gives "is not a program"
    (`RunTarget.cpp`), and Launch Settings has no program field. Add one (VS's "Command"): start that exe, debug with
    breakpoints in the DLL. Check that breakpoints in a DLL loaded later bind with the current debugger.
  - bobc has no debug info yet, so a bob DLL steps at the instruction level only until it does.
- **Templates are folders with placeholders** (`.codetools/templates` and the install folder), so a new template is
  no code change. An MCP tool lets Claude use them too.
- **Dependencies on our own libraries, both ways** (newui; later Blend2D or the GPU fork): copy cpp_codetools' own
  pattern. `CMakeLists.txt` always declares a `FetchContent` pinned to a tag or commit, so a fresh clone builds
  anywhere. A local checkout is a per-machine choice: New Project writes `FETCHCONTENT_SOURCE_DIR_<NAME>` into
  `CMakeUserPresets.json` (gitignored). The dialog offers "use local checkout" (path filled in when one is found) or
  "fetch" (branch or tag); switching later is one preset value and a reconfigure.
- **newui template must carry:** the reflectgen venv bootstrap from cpp_codetools' `CMakeLists.txt` (newui's CMake
  stops without it), and a pin to newui's main line, not the `cpptools` branch.
- **New File** (Ctrl+N), and New File in the explorer that adds it to a target through the CMake edit service.
- **Add Target:** the CMake edit service's planned next step (`ide-plan.md`, CMake project editing); New Project uses
  it for the first target.
- Viability: Now. No new dependency; most of the work is the templates and a small dialog.

### 35. Git integration — **Built**: 35a and 35b (2026-12-28), 35c (2026-12-29); what is left is listed at the end

Replaced `ide-plan.md`'s "git status" (Later) and the "change marks against the last commit" idea.

**Approach: run the user's `git.exe`, don't link libgit2.** It is what the main IDEs converged on: VS Code spawns the
system git; JetBrains requires an installed git; Visual Studio 2015 used libgit2 and switched to git.exe in VS2017;
GitKraken moved from libgit2 to the git executable. The user's config, credentials, hooks, LFS and line-ending settings
then behave as on the command line. Machine formats: `status --porcelain=v2 -z`, `blame --porcelain`, `diff`. Run
through `build::Process`, async. Zed is the one hybrid (libgit2 for local index/blob reads, git for the rest); consider
that only if profiling on LLVM shows spawning git is too slow for gutter diffs.

| Tier | Piece | Size | Built on |
|---|---|---|---|
| 35a | Branch in the status bar; modified/added/untracked badges in the explorer | Small | `status --porcelain=v2`, refresh on save, focus, `.git/index` change |
| 35a | Gutter change bars against the last commit; per-hunk revert | Small–medium | Committed text once per file, diffed with `claudepanel::TextDiff`; revert through the document edit service (one undo) |
| 35b | Diff view (file vs last commit or staging area) | Medium | Unified first (TextDiff rendering exists); side-by-side later |
| 35b | Changes panel: stage/unstage files, message, commit; hunk staging | Medium | Hunks via a generated patch to `git apply --cached` |
| 35b | Blame at the end of the current line; blame gutter | Small–medium | `blame --porcelain -L`; end-of-line text needs TextInlay (NF-43) |
| 35b | Branches, fetch, pull, push | Medium | `GIT_TERMINAL_PROMPT=0`; credentials through `GIT_ASKPASS` into the IDE's own prompt (VS Code's approach); Git Credential Manager's own window also works |
| 35b | "Write the commit message" button | Small | Claude panel (Zed ships the same) |
| 35c | Merge conflicts: marker highlighting with keep mine / theirs / both | Small | Built 2026-12-29 (mockup: `bluesky/mockups/git-conflicts.html`); notes below |
| 35c | Three-way merge editor | Large | Built 2026-12-29 (mockup: `bluesky/mockups/git-merge-editor.html`); notes below |
| 35c | Branch graph | Medium–large | Built 2026-12-29 (the History tab, below) |
| 35c | History of one file | Small | Built 2026-12-29 (below) |

Things to get right from the start:
- **Line endings:** fetch the committed text with `git cat-file --filters`, so `core.autocrlf` doesn't mark every line
  changed.
- **Large repos:** run status in the background, debounced; use git's fsmonitor and untracked cache. Measure on LLVM.
- **Outside changes:** git run in a terminal or by Claude changes the repo behind the IDE; watch `.git` and refresh.
- **Submodules and worktrees:** `.git` can be a file pointing elsewhere; the "Claude in a git worktree" idea needs
  worktrees handled.
- **Deleted lines shown inline (newui question, decide before inline hunks):** Zed had to rebuild its text buffer
  because its first version drew deleted hunks outside the editor's line coordinates. Decide whether TextInlay can
  hold whole lines or the text control needs real "block" lines.

**As built, 35a and 35b (2026-12-28).** `include/git`, `src/git` (runs git, reads its formats, line changes and patches; no UI),
`ide/git` (the IDE's side), `src/git/askpass_main.cpp` (`codetools_askpass.exe`).

- **Status**: the branch with ahead and behind in the status bar (a click lists the branches); a ringed icon left of
  the file icon in the explorer and on editor tabs (open: not staged, filled: staged, half: partly; a dot on folders with changes below,
  the conflict icon on those with a conflict), ignored files dimmed. Explorer rows keep the place when unchanged, tabs don't; without a
  repository there is none. Read again about 300 ms after a save, a change on the disk or under
  `.git`, and when the window comes to the front. A `.git` file (worktrees, submodules) is followed. Timings: benchmarks.md.
- **Change bars** in their own lane, against the last commit. A click on one shows the old
  lines with Revert (one undo step), Stage, Show Diff and next/previous. **Alt+F5 / Shift+Alt+F5** go to the next/previous change.
  Deleted lines are only in that window, not inline.
- **Diff tab, lines paired by what they say** (2026-12-29; `git::align`, `ide/git/DiffText`; mockup bluesky/mockups/diff-viewer.html): a line
  whose indentation alone changed is shown once, tinted, with one badge a run ("indent -4, 16 lines"). In Python, YAML, makefiles and the like,
  and inside strings, it counts as changed. "Stage Change" works on `git::align`'s changes; the margin's bars still use the exact line diff.
- **Diff tab, easier to read** (2026-12-29): the editor's font and syntax colors, each version lexed whole; old and new line numbers and the
  sign in the margin (newui `GutterLabel`), so a copy is code only, without the headings; a heading names the method or class it is in
  (`ide/git/Declarations`, from the tokens: C++, bob, Python); an overview strip; **F7 / Shift+F7** for the next/previous change (Alt+F5 stays the
  editor's). Revert Change edits the file's tab behind the diff as one undo step, and saves it when it had no unsaved edits. Not for a
  file that is new or deleted as a whole.
- **Diff tab, side by side** (2026-12-29): the switch in the header, or Options > Text Editor > Git > Diffs open (`git.diffLayout`); a diff opens
  with the one used last. Each row has one on the other side, with hatched ones where that version has no such line; the two scroll up and
  down together by row, sideways each on its own. Stage, Revert, F7 and Copy work from the side the caret is in.
- **One line that became several, or back** (2026-12-29; `AlignedLine::oldCount`/`newCount`): opening up `{ }` pairs the line with all of them, for
  60% of the words the same. Words are compared across the lines, so only real edits are marked; a "line breaks only" badge says there are
  none. Cases: `DiffBraces` in test_diff_text.cpp. Later, if wanted: curved connectors, Ctrl+click to a definition.
- **Diff tab**: read-only, unified, words marked inside changed lines; against the last commit, or either side of the staging area.
  "Stage Change" / "Unstage Change" there is how a hunk is staged. What is staged is the saved file, never unsaved text.
- **Changes panel** (View or Git menu): staged and unstaged files, stage, discard (asks), message with the first line counted to 72,
  Commit Staged, Commit All, amend. "Write with Claude" sends the staged diff (24 KB at most) and puts the answer in the message box.
- **Blame**: a note painted after the end of the caret's line (`TextController::setLineNote`), after a pause. Not a TextInlay (which
  would be text the caret moves through) and not a margin. Options > Text Editor > Git > "Who changed the line" turns it off.
- **Branches**: switch, create, delete, fetch, pull, push (the first push asks for the remote and branch). A switch that changes are in
  the way of offers "Stash and switch". Passwords go from `codetools_askpass.exe` to the IDE's prompt; Git Credential Manager works too.
- **Repository view** (2026-12-29; Git > Repository, or the switch at the top of the Changes panel): branches, remotes, stashes, tags,
  worktrees, who commits, trust; a row's menu has what can be done with it, what loses something asks. Read only while it shows.
  "Compare with" and a stash's "Show Changes" list the files in a quick pick, which opens a diff tab between two commits. Deleting a
  branch on a server is left to the terminal.
- **SSH key** (2026-12-29; Git > SSH Keys, or a remote's menu): use a key or make one, copy its public half, open the site's page, compare the
  server's fingerprint, test, switch the remote. A key without a usual name (`id_ed25519`, `id_rsa`) is named in the repository's own
  `core.sshCommand`. Azure DevOps takes only RSA; Bitbucket's SSH host is `ssh.bitbucket.org`.
- **MCP**: `git_status`, `git_diff`, `git_log`, `git_blame` read; `git_commit` asks every time. Fetch, pull, push and branches are left
  to the user. **Python**: `codetools.git`.
- **Merge conflicts** (2026-12-29; `git/conflicts`, `ide/git/Conflict*`): in the text of a file git has in conflict, mine is blue and theirs purple,
  what differs is marked, and the marker lines name the branch and its last commit. Keep Mine / Keep Theirs / Keep Both / Compare stand on
  the first line of each; a choice is one undo step. The bar above the text counts them, and offers Stage File when none is left, then the next file
  or Commit Merge: nothing is staged by itself. F7 / Shift+F7 go between them. Keep Both says so when similar lines are then in there twice. A
  conflict with a second `=======` line has no links: where a side ends isn't known. In a rebase git swaps the sides, so they are "First" and
  "Second"; going on with the rebase is left to the terminal. The Changes panel lists them first and commits nothing before they are staged;
  staging a file that still has markers asks. Problems has one row for each instead of what the markers break.
- **Merge editor** (2026-12-29; `git/merge`, `ide/git/Merge*`): Open Merge Editor, in the bar above a conflicted file, in the file's menu in
  Changes and under Git > Merge Conflict. Mine and theirs above, the result below or in the middle (the choice is kept), and the text before
  both changes behind Show Before. A side, or single lines with the sign beside each, go into the result, which can also be typed in; changes
  of one side are in from the start and can be taken out. Nothing typed is replaced without Start Over; every step goes back with Undo. Save
  writes the file through its own editor, with git's markers around what is still open, so either editor can go on with it; an edit from
  elsewhere is read again, or asked about when there are unsaved changes. Save and Stage needs every conflict settled, then goes to the next
  file. Ask Claude sends one conflict (both sides, the text before, 12 lines around it) and puts the lines of the answer's code fence in the
  result as if typed; nothing is saved by itself. Not for a file that one side deleted, or one that isn't UTF-8.
- **History tab** (`git/history`, `ide/git/History*`; Git > History, the Repository view's button, a branch's "Show in History"): the graph of
  all branches, the main one always the straight line on the left. It opens with commits in a row folded; the switch is remembered. Picking a
  branch, or clicking its label, fades the rest and says when the main branch got it and by which commit. A commit's files open as diffs; it can
  be compared with what is checked out, or branched from. Read only otherwise: no rebase or cherry-pick. The last 50,000 commits.
- **History of one file** (Git > History of This File, or a file's menu in the explorer, the Changes panel and a commit's list of files): the
  commits that changed it, through its renames (`git log --follow`), in a tab of its own. Compare shows the file then and as it is checked
  out; In Graph shows the commit in the History tab.
- **The Repository view's branches** are grouped by whether the main branch has them, with how many commits it lacks, or since when it has them;
  "Delete the N merged branches..." asks, then uses `git branch -d`.

**What is left** (none of it started):
- **Over MCP**: fetch, pull and push, and switching, creating or deleting branches. Left out on purpose so far: they are the user's.
- **Going on with a rebase** in the IDE (`git rebase --continue`, skip, abort). Its conflicts can be settled and staged here; the rest is
  for the terminal. The same for the later commits of a cherry-pick or revert of several.
- **Starting a rebase, a cherry-pick or a revert**: the History tab is read only.
- **Deleting a branch on a server.**
- **Conflicts that aren't lines of text**: a file one side deleted, or one that isn't UTF-8, is not for the merge editor.
- **Diffs**: deleted lines shown inline in the editor, staging single lines, what changed inside a submodule.
- **Ask Claude** in the merge editor has only been tried with the fake sidecar, not with a real answer.

### 36. Linux and macOS — *Step 1 built* (newui branches merged, 2026-12-27); steps 2–6 not started

Checked 2026-12-21 against newui's `linuxport` (75d4fb7) and `macport` (b4a8732), both last committed 2026-12-19.

**newui is far along.** `linuxport`: its plan's phases 0–3 and G1 (Wayland windows, popups, dialogs, clipboard,
HarfBuzz/bidi text, IME, drag and drop, pen, pinch, GUI automation, Vulkan views); runs on GNOME. `macport`: phases
0–3 and Metal (CoreText text, menus, dialogs, drag and drop, GUI testing, signed hardened-runtime bundle).

**But cpp_codetools builds against newui's `cpptools` branch**, which neither port has: about 24 commits (~8,900 lines)
not in the ports, 140–190 in the ports not in it, and 48 of the 101 files `cpptools` changed are changed in the ports
too (`text.h`/`text.cpp`, `controls`, `rootview`, `view`, `frame`). The ports rebuilt the text engine; `cpptools`
added text folding on the old one. **Merging the three is step one and the riskiest step.**

**Already portable.** `lex`, `classmodel` and `cpptools` compile with g++ on Linux against libclang 18, and
`cpptools_bench` runs all three phases there. `cmakemodel`, `cpptools_codegen` and `cpptools_analysis` have no Win32
code, except the code-size view's COFF reader (`coffobj.cpp`): switch it to LLVM's object library, which reads ELF and
Mach-O too.

**Structural blocker: editors are native child windows.** Each `NativeEditor` (C++, Designer, class diagram, hidden
buffer) owns a `RootView` and its own child window; `DocumentTabs` positions them with `ShowWindow`. The ports have one
native surface per window (Wayland has no child windows, only subsurfaces), so `ide-plan.md` open question 3 becomes
required: editors move into the frame's view tree. Medium–large (`NativeEditor` and subclasses, `DocumentTabs`, focus
and keyboard routing, automation exposure); do it on Windows first. Also unblocks the unified `.h`/`.cpp` view and
inline peek.

| Piece | Today | Linux / macOS | Size |
|---|---|---|---|
| Processes (build, run, Claude sidecar) | `src/build/process.cpp`: `CreateProcess`, pipes, job objects | `posix_spawn`, pipes, process groups | Small–medium |
| MCP server, `codetools_mcp` bridge | Named pipes (`src/mcp/pipe.cpp`) | Unix domain sockets | Small–medium |
| Toolchain environment | VS developer environment capture (`devenv`) | Not needed; find gcc/clang, `xcrun` | Small |
| Paths | Windows path rules (`paths`) | POSIX rules | Small |
| Scattered Win32 calls | `GetKeyState`, `GetCursorPos`, `GetDoubleClickTime`, `ShellExecute`, `commdlg`, shutdown-block reason | newui equivalents (the ports have key state and dialogs), `xdg-open` / `NSWorkspace` | Small |
| Claude usage lookup | WinHTTP (`account_usage.cpp`) | libcurl, or the Python sidecar | Small |
| Text offsets | `lex`/`analyzeCpp` on `std::wstring` (32-bit `wchar_t` on both) | Make editor and `lex` offsets agree with newui's UTF-16 text | Small–medium |
| Code-size view | COFF only | LLVM object library | Small–medium |
| Debugger | `src/dbg/session.cpp` (~1,500 lines) on dbgeng + CodeView; `include/dbg/session.h` is std-only | Feature 41's `DapSession` (RH-4) with a local `lldb-dap` or GDB (decided 2026-12-29, instead of a backend on LLDB's SB API); macOS signing/entitlements, Linux ptrace permission | Small–medium after RH-4 |
| GUI tests, GUI benchmark | `GuiDriver`: Win32 `SendInput` + named pipe | The ports' automation socket with in-app input injection; keeps the 20 GUI test files | Medium |
| LLVM 23.1.2 per platform | From-source Windows build | The same version built per platform (libclang, libtooling, LLDB if used); distro/Homebrew LLVM won't match the C++ API | Build time |
| VS extension | Frozen | Left out of non-Windows builds | — |
| CMake | MSVC options (`/utf-8`, `/MD`, DLL copy helper) | Guard per platform | Small |

**Order:**
1. Merge newui `cpptools` with `linuxport` and `macport`; Windows stays green. **Done 2026-12-27:** cpp_codetools builds
   against newui's `main`, so the branch counts above are history.
2. Headless cpp_codetools on Linux (WSL): libraries, unit tests, `cpptools_bench`; process and socket ports.
3. Editors into the view tree, on Windows.
4. The IDE window on Linux, then macOS (the platform glue above).
5. The debugger: RH-4's `DapSession` with a local adapter.
6. `GuiDriver` on the socket transport (GUI tests and benchmark).

Linux first: the WSL loop already exists for newui, and the toolchain matches the smoke runs. Without the debugger,
about one milestone; the debugger about another.

### 37. Python scripting — **Built** (PY-0 to PY-4, 2026-12-23)

Embedded Python in the IDE, as `ide-plan.md`'s "Scripting (future: Python)" section designs it, reusing curvy's
(`jimcrafton/curvy`, branch `v2`, checked 2026-12-21 at 8275781: about 6,000 lines in `src/scripting/`, 2,900 in
`src/ui/scripting/`). **The user wants it sooner rather than later:** it goes first in M4, ahead of the language
basics, and its host-interface step also tidies the MCP layer those features use.

**From curvy:**

| Piece | In cpp_codetools |
|---|---|
| Interpreter start: isolated `PyConfig` from a bundled folder, no PATH/registry/`PYTHONHOME`; `findPythonHome`, `executableDirectory` | As is (curvy's `PythonRuntime` lives in jitnodes: copy it out) |
| `ScriptConsole` engine: persistent scope, run on the main thread or in the background with calls posted to the main thread, cancel/Escape, time limit, syntax check, output and traceback | Adapt: `run()` takes curvy's `SketchDocument`/`SelectionModel`; becomes an IDE context |
| Host-interface pattern (`scriptmodule.h`) and main-thread guards | As is |
| pybind11 (vendored); CMake that checks, copies and installs the bundled Python, pruned | As is, on the one shared runtime (below) |
| API snapshot test (`curvyPythonApi.txt`, regenerated by an environment variable) | As is |
| Python lexer (`python_lexer`, `python_language` in curvy's copy of `lex`) | Back into cpp_codetools' `lex`: `.py` highlighting in the IDE |
| Console panel (`pyconsolepanel`, `scriptingcontroller`) | Adapt; scripts are edited in the IDE's own editor |
| curvy's document, node, asset and timeline bindings | Not reused |

Code moves by copy, as `lex` already does between the two; a small shared library only if they keep diverging. Not in
newui (it shouldn't depend on Python).

**New here:**
- **Host interfaces shared with MCP.** The ~50 MCP tools are JSON handlers in `ide/Mcp*.cpp`. Move each operation into a
  plain C++ host interface (documents, build, CMake, class view and edits, Designer, debugger, problems/output,
  commands by id); the MCP handler and the Python binding both call it. One API, two front ends.
- **The `codetools` module** over those hosts, with its API snapshot test and a doc like curvy's `py-curvy-module.md`.
- **Events:** file saved, build finished, debugger stopped, folder opened (curvy's asset events show the shape).
- **Undo:** a script run is one undo step across every file it touched, through the class edits' multi-file undo path.
- **One bundled Python.** The Claude panel ships python-build-standalone CPython 3.13.18 as its sidecar; curvy embeds
  python-build-standalone 3.13 too. Use one runtime for both: it must carry the headers and import library for
  embedding, and pybind11 is built against that exact version.
- **Run a script:** a command (and MCP tool) to run a `.py` file from the folder, plus `.codetools/scripts/` for
  project scripts shown in a menu.

**Steps:**

| Step | Content |
|---|---|
| PY-0 | Copy curvy's runtime start, `ScriptConsole` engine, pybind11 and Python CMake; one bundled Python shared with the Claude sidecar; a REPL panel that runs `print(1+1)`. Python lexer into `lex`. **Built 2026-12-23** (below) |
| PY-1 | Host interfaces for documents, commands by id, problems and output; MCP handlers moved onto them; the first `codetools` module (open, read, edit, save, run command); API snapshot test. **Built 2026-12-23** (below) |
| PY-2 | Hosts and bindings for build/configure/run, CMake edits, class view and class edits; one undo step per script run. **Built 2026-12-23** (below) |
| PY-3 | Events; run-script command and MCP tool; `.codetools/scripts/` menu. **Built 2026-12-23** (below) |
| PY-4 | Designer and debugger hosts and bindings. **Built 2026-12-23** (below) |

**PY-0 as built (2026-12-23, from curvy 5e9eb9d):**
- `src/scripting/` is the `scripting` library: `PythonRuntime`, `ScriptConsole`, the `codetools` module (so far
  `Cancelled` and `progress()`), and the main-thread guards for PY-1's bindings (`scriptmoduleinternal.h`, `guardClass`).
  No newui, no `ide/`. A host is an abstract class in `scriptmodule.h` that a controller implements.
- `ide/scripting/` is the Python Console panel (View > Python Console): one input line, history, Cancel or Escape. Python
  starts with the first line that is run. MCP cannot run `view.pythonConsole`.
- The one Python is `claude/python`, built by `cmake/python.cmake`; the DLLs are also copied next to the exe.
  `CPPTOOLS_SCRIPTING=OFF` leaves the interpreter out. `cmake --install --component python` installs it pruned.
- Different from curvy: scripts don't see the bundle's `site-packages` (the Claude SDK's); Escape works only in the
  console; the last 128 KB of a run's output is kept; closing the window waits at most 2 s for a script that is inside a
  call that doesn't return.
- Cancel cannot interrupt a long call into C (`time.sleep`, a socket): it takes effect when that returns.
- Not done: Python's own entry in Fonts and Colors (it uses "All languages"), folds, multi-line input.

**PY-1 as built (2026-12-23):**
- `include/scripting/idehosts.h` has the interfaces (documents, commands, problems, output) as plain data; `ide/hosts/`
  implements them; `IdeContext::hosts` hands them to `McpController` and `ScriptingController`. Policy, questions and whose
  edits they were stay in `McpController`.
- The module is described in `py-codetools-module.md`; its API snapshot is `unittests/data/codetoolsPythonApi.txt`.

**PY-2 as built (2026-12-23):**
- `BuildHost`, `CMakeHost` and `ClassHost`, with the MCP handlers moved onto them. Trees (`cmake_target`, `class_*`) cross as
  JSON text, which Python turns into dicts. `diagram_edit` is still in the MCP handler, with the Designer and debugger tools.
- One undo step per run: `ClassEdits::record` and `joinRun` join each edit to the run's step as it is made, so nothing is held
  open while a script runs. An edit by someone else in between starts another step.
- Running the program has no call of its own: `run_command("run.start")`.

**PY-3 as built (2026-12-23):**
- `codetools.on`/`off` for file_saved, build_finished, debugger_stopped and folder_opened: `ScriptingController` listens to the
  controllers and `ScriptConsoleModel` queues the events until no script runs.
- Tools > Scripts, `script.runActive`, and `run_script`, `script_status`, `script_cancel` for MCP. Decided with the user:
  `run_script` asks on every run, at the full policy too, and git sees `.codetools/scripts/`.
- `Command::userOnly` marks commands MCP can't run at any policy, or `run_command` would be a way round the question.
- What one Allow covers (2026-12-24): `run_script` records the `.py` files the script could import, the bar names those changed
  over MCP or unsaved, a change before the answer refuses the run, and the run imports only the recorded texts. Its event handlers
  go when it ends. A script file's handlers go when another folder opens (`folder_opened` ones stay unless it is a script of the
  old folder); the console's stay. The console's Handlers list and `codetools.handlers()` show them.
- Not done: making a new script from the menu, keys for scripts, choosing arguments in the menu.

**PY-4 as built (2026-12-23):**
- `DesignerHost` (`ide/hosts/DesignerHostController`) and `ClassHost::editDiagram`, with the `designer_*` and `diagram_edit` MCP
  handlers moved onto them. `controllerApi` stays in the MCP handler: its parse takes seconds, on the pipe thread.
- `DebuggerHost` gives Python the `debug_*` commands of `dbg::DebugService`, over the same session and never waiting; the waits
  are in Python. MCP's debug tools are not moved: they were on that service already, with their own policy and launch folders.
- `debug_start()` without a program is F5 (`RunController::startDebugging`), and says why when nothing starts.
- A run's undo also takes back design and diagram edits, and deletes a controller header the run created.

Viability: Now. No new subsystem beyond what curvy already runs; PY-1's refactor is the main cost and pays off for MCP too.
On Linux/macOS (feature 36) it rides on the same runtime approach curvy will need.

### 38. Terminal panel, and Claude's shell in it — **Built** (TM-0 to TM-3, 2026-12-22 to 2026-12-24)

A real shell in a dock panel: PowerShell, cmd, or a developer prompt. `ide-plan.md` "Later" has listed "a terminal pane"
since the start, but nobody had designed it. It isn't feature 37's console, which is a Python REPL for scripting the IDE.
Both can be tabs in the bottom dock.

**Why now (user, 2026-12-22).** Asked to "run gui tests", the Claude panel could build but not run them. It has no
shell, and the only way it can start a program is `debug_launch` (`ide-claude-panel-plan.md` §10). Claude Code in Visual
Studio has a shell, but its commands run where nobody sees them, and a shell write gets around the VS diff gate. A
terminal panel gives the user a shell in the IDE. It can also give Claude a shell whose commands you watch as they run
and can stop, which keeps the Claude panel's "you see what Claude does" rule.

**Design:**
- **ConPTY** (`CreatePseudoConsole`, Windows 10 1809 and later), not just redirected pipes: colours, progress bars,
  `cls`, cursor movement and interactive programs (gtest's colour output, `git add -p`) work. Windows only; on Linux and
  macOS (feature 36) the same session class sits on `forkpty`.
- **The shell runs under `build::Process`'s job object** (ConPTY's child attached to it). Closing a tab, the panel or
  the IDE ends the whole tree it started.
- **A VT parser and a character grid view.** VT/xterm sequences (SGR colours including 256 and truecolor, cursor
  movement, erase, alternate screen, OSC title), into a grid with scrollback (10,000 lines by default), selection, copy
  and paste, resize (`ResizePseudoConsole`), and find. This is most of the work. The view is a `newui::SubView` in the
  IDE (`ide/`), not in NativeEditControls, since it isn't a text editor.
- **Profiles** in settings (`terminal.profiles`): PowerShell, cmd, and **Developer PowerShell**, which runs the preset's
  `vcvars64.bat` first (CLAUDE.md's build recipe in one tab). Every profile starts in the open folder. Several tabs, each
  with its own shell. Opening another folder leaves running tabs alone and starts new ones in the new folder.
- **Links in the output:** `file(line,col)`, `file:line:col` and gtest's `file(line): error` become clickable when
  they name a file under the open folder. They use the same parser as the Problems list.
- **Environment:** the IDE's environment, minus the credential variables the Claude sidecar strips
  (`ide-claude-panel-plan.md` §5a), so a `claude` started in the terminal can't bill an API account by accident.

**Claude's shell (after the panel works).** A new IDE tool `terminal_run {command, profile?, timeoutSeconds?, wait?}`.
It runs the command in a terminal tab of its own, marked "Claude", where it shows as it runs, and answers with the exit
code and the last lines of output (`terminal_output` / `terminal_cancel` for long runs). The engine's built-in
`Bash`/`PowerShell` stay disallowed in the sidecar: Claude's shell is this tool, so it always runs in view and under the
IDE's approvals.
- **Approval:** asked every time by default, at every policy level; the IDE's bar shows the full command, the profile and the
  folder. *Always allow* is for one exact command in this folder (no prefixes or wildcards), in `claudeAlwaysAllowCommands`
  (private state, never the project's). See `ide-mcp-security.md`, "Commands".
- **Edits:** a shell command can write files the editor never sees. When a `terminal_run` ends, the IDE reloads the
  open documents whose files changed (the disk-change rule), and lists the changed files under the folder in the turn
  summary ("changed by a command", not undoable by "Undo this turn"). The card says so.
- Outside MCP clients get the same tool at the standard policy level.
- The C-8 run tools (`ide-claude-panel-plan.md` §10) remain the structured way to run tests (a gtest summary, a target
  by name, ask once). The terminal covers everything else.

**Steps:**

| Step | Content |
|---|---|
| TM-0 | Spike: ConPTY + job object running `pwsh`, raw output into the Output panel; check gtest colour output, Ctrl+C, resize, and that closing ends the tree |
| TM-1 | VT parser (pure, unit-tested on recorded output from PowerShell, cmd, cmake, ninja, gtest, git) and the grid model with scrollback |
| TM-2 | Terminal panel: grid view, input (keys, paste, Ctrl+C), selection and copy, resize, tabs, profiles including Developer PowerShell, file links, find |
| TM-3 | `terminal_run` / `terminal_output` / `terminal_cancel` (against PY-1's host interfaces), Claude tab, approval rule and Always-allow entries, changed-file reload and turn-summary rows. **Built 2026-12-24** |

**Tests:** unit tests for the VT parser (each sequence; split reads; invalid input) and the grid (wrap, scroll, alternate
screen, resize). GUI tests: open a terminal, type `echo hi`, see it; Ctrl+C stops `ping -t`; a `file(12,3)` link opens the
file at that line; closing the tab ends a child it started. With the fake sidecar: `terminal_run` asks, runs in the Claude
tab, answers the exit code; a command that writes a file under the folder reloads its open document and shows in the
turn summary.

**TM-3 as built (2026-12-24).** `ide/McpTerminalTools.cpp` over `scripting::TerminalHost` (`ide/hosts/TerminalHostController`);
`ide/terminal/`: `CommandRun` (one run), `CommandMatch` (what may be always allowed), `CommandQuestion` (the bar's text),
`FolderWatch` (what changed).
- Every command gets a new shell in the same Claude tab, so `cd` and variables don't carry over. The run ends when its shell
  ends. The command is shown as a heading above the tab, not in the grid: ConPTY repaints from an empty screen.
- An always-allowed command runs its `.exe` without a shell.
- The tab comes to the front without taking the keyboard, and stays behind while the user types in another terminal.
- Only built-in profiles. A command for Command Prompt must be one line.
- Changed files come from `ReadDirectoryChangesExW`, with one walk of the folder if Windows dropped some. Not `git status`: a
  repository's settings can make that start a program.
- Tests: `ide_tests` (`test_command_match.cpp`, `test_command_run.cpp`), `codetools_guitests` `CommandGui.*`.

Viability: Now. TM-0 to TM-2 touch no other lane's files (a new `ide/terminal/`, a menu item). TM-3 is a new MCP tool, so
it waits for PY-1 (lane 1) or is written against its host interfaces. Risk: the grid view's text drawing goes through
newui's text APIs, which lane 2 is changing; keep that layer thin.

### 39. Toolbars — **Built** (TB-0 to TB-4, 2026-12-27)

**Why (user, 2026-12-22).** The IDE has menus and keys but no toolbars. Toolbars dock at the top: a base toolbar, plus
toolbars that areas and editors add. The Designer's toolbar moves there, and Claude, Build and Debug get their own.

**What exists:**
- newui's `Toolbar`, `ToolbarButton` (icon, text, toggle) and `ToolbarSeparator` (`controls.h`).
- `CommandsController` (`ide/CommandsController.h`): every action is a `Command` with an id, `run`, `enabled` and a
  key. Menus only name ids (`bindMenus`). Toolbars do the same, so nothing is written twice.
- The Designer's bar today: the VSIX-era `Workspace::topBar()` (New, Open, Save, Undo, Redo, the surface switcher)
  inside `DesignerView`, inside the tab. It is shared with the frozen VSIX and the testharness.
- The Build panel's own toolbar row (`buildpanel.newui` `buildToolbar`: preset, target, Configure, Build, Rebuild,
  Clean, Cancel).

**Design:**
- **The toolbar tray:** a band under the menu bar, the full window width. It holds toolbars left to right, wrapping to
  a second row when they don't fit (rebar-like). A toolbar that still doesn't fit gets an overflow chevron (») with
  the rest as a menu. There are no floating toolbars and no other docking sides for now.
- **Toolbars are data, items are command ids.** A `ToolbarSpec` has an id, a title, a context and items. The item kinds:
  - a command button
  - a toggle command (the `Command` gains `checked`)
  - a drop-down bound to a model (the preset and target)
  - a separator
  - a custom view, from a factory, for the rare item that is neither
- `Command` gains `title`, `icon` and `tooltip`. The tooltip adds the key ("Build (Ctrl+Shift+B)"). Menus can show
  the same icons.
- **Enabled and checked state:**
  - `CommandsController` gets `invalidate()`. The places whose state commands read call it: active document changed,
    build started or finished, debugger state changed, Claude turn started or finished, the Designer's selection or
    undo stack changed.
  - The tray re-reads its items' `enabled` / `checked` once per posted, coalesced refresh. No polling on idle.
- **Contexts:** a toolbar is shown always (Standard, Build, Debug, Claude), or only while its context holds. For now
  the one context-only toolbar is the Designer's, shown when the active tab is a Designer.
  - A context toolbar appears and disappears in place, at the end of the first row, so it doesn't push the others
    around.
  - The Debug toolbar is always shown. Its step buttons are disabled until a session is paused, rather than the
    toolbar appearing only while debugging; that keeps the layout still.
- **The toolbars:**
  - **Standard:** New File (feature 34 NP-0), Open Folder, Open File, Save, Save All, Undo, Redo, Find. Save, Undo and
    Redo act on the active document, the Designer included. That replaces the Designer bar's own New, Open, Save, Undo
    and Redo.
  - **Build:** the preset and target drop-downs, Configure, Build, Rebuild, Clean, Cancel. They move out of the Build
    panel, whose row goes, so the panel is only its output; the panel keeps a Cancel next to a running build's output.
  - **Debug:** Start Debugging / Continue (F5), Run Without Debugging (Ctrl+F5), Break, Stop, Restart, Step Over, Step
    Into, Step Out, Toggle Breakpoint, Attach. Start and Continue are one button that changes with the state.
  - **Claude:** Ask Claude about the selection, Fix Problem, Fix Build Errors, Stop, New Conversation, Show Claude,
    and a small usage read-out ("5h 2%", a custom item fed by `UsageTracker`) that opens the Usage panel.
  - **Designer** (contextual), migrated from `Workspace::topBar()`: the Design / Source switch, the arrange operations
    the Designer already has (`designer_edit`'s align, distribute, match size, z-order), Toolbox and Properties
    toggles, Create Controller, Ask Claude about the selection. New / Open / Save / Undo / Redo go to Standard.
- **Migrating the Designer's bar:** `DesignerView` gets an option not to build `Workspace`'s top bar. The IDE sets it,
  and the VSIX and testharness keep their bar (the VSIX is frozen: keep it building, no new work). The Designer's
  actions become `designer.*` commands whose `enabled` checks for an active Designer tab, so MCP's `list_commands` /
  `run_command` reach them too.
- **The user's choice:**
  - View → Toolbars, and a right-click on the tray, list every toolbar with a check mark to show or hide it.
  - Order, rows and hidden toolbars are kept in the user settings (`toolbars.layout`), not per folder.
  - "Reset toolbars" is beside the existing "Reset layout".
  - Dragging a toolbar by its grip to reorder it comes later.
- **Look:** 16 px icons and text-free buttons by default, with the title and key in the tooltip. A per-toolbar "Show
  text" option. Icons come from the existing icon set (light and dark variants) and are re-read on a theme change
  (IDE-08). The tray uses the window's chrome roles, so it follows dark mode.

**Ownership (CLAUDE.md):**
- `ToolbarTray : newui::SubView`, owned by the IDE window's root view, under the menu bar.
- Each toolbar is a `newui::Toolbar` owned by the tray.
- `ToolbarsController : newui::Controller`, owned by `IdeWindowController`, keeps the specs, builds the tray's toolbars
  from them and refreshes them on `invalidate()`.
- Areas register their specs in `bind()`, as they register commands today. Specs are plain data.
- If the tray proves itself (a second app wants one), it is a candidate for newui, under the same rule as
  `StackedBar` (`ide-claude-panel-plan.md` §12.4).

**Steps:**

| Step | Content |
|---|---|
| TB-0 | `Command` title, icon, tooltip and `checked`; `invalidate()` and the coalesced refresh; `ToolbarTray`, `ToolbarsController`, `ToolbarSpec`; the Standard toolbar |
| TB-1 | Build and Debug toolbars; the Build panel's row moves out; drop-down items bound to the preset and target |
| TB-2 | The Designer toolbar: `designer.*` commands, `DesignerView`'s option to leave out `Workspace`'s bar, the contextual show and hide |
| TB-3 | The Claude toolbar and its usage read-out |
| TB-4 | View → Toolbars, the tray's context menu, the kept layout, Reset toolbars, overflow chevron, "Show text" |

**Tests:**
- Unit tests: spec to items, enabled and checked refresh after `invalidate()`, context visibility, the layout's
  round trip, unknown command ids reported (as `bindMenus` does).
- GUI tests:
  - the Build button builds, and is disabled while a build runs
  - the Designer toolbar appears with a Designer tab and goes when another tab is active
  - Step Over is enabled only while paused
  - hiding the Claude toolbar survives a restart
  - the tray follows a theme switch

**TB-0 as built (2026-12-27):**
- `ToolbarTray` (rows, tooltips), `ToolbarsController` and `ToolbarSpec` (command and separator items, `shown` as the context); the
  Standard toolbar under the menu bar. New commands: Save All (Ctrl+Shift+S), Undo, Redo, Find, also in the menus and the palette.
- A command's title is its menu item's (`bindMenus`), so there is no `title` field; `icon`, `tooltip` and `checked` are on `Command`.
- `CommandsController::invalidate()` is called when a tab, or its dirty or undo state, changes (`DocumentTabs::onStateChanged`,
  `NativeEditor::canUndo()` / `canRedo()`), when the folder changes, and after any command.
- Undo in a class diagram is the last class edit's, as Ctrl+Z is there. Undo, Redo and Find register no keys: those belong to the
  focused view.
- newui: `View::setClickTakesFocus(false)` (a press leaves the keyboard where it is), and toolbar icons drawn in `currentColor`
  take the text color, for dark mode.
- Not yet: menus don't show the icons; custom items come with TB-3.

**TB-1 as built (2026-12-27):**
- Build toolbar (`BuildController::toolbar()`): the preset and target lists, Configure, Build, Rebuild, Clean, Cancel. The Build
  panel keeps a status row: the status, "Create bob.json5", and a Cancel that shows while something runs.
- Debug toolbar: Start Debugging / Continue, Start Without Debugging, Break, Stop, Restart | Step Over, Into, Out | Toggle
  Breakpoint, Attach.
- `ToolbarItem::list(ToolbarDropDown)`: rows, selected row and enabled are functions read at each refresh, as a command's state is;
  the list keeps its own copy of the rows, so nothing depends on which goes first when the window closes.
- New: `debug.restart` (Ctrl+Shift+F5). What F5 built is built again; a program that was picked is just started again. Off for
  an attached process, a dump, and a program MCP started.
- Changed: the steps need a stopped program, Break a running one, F5 is off while the program runs, and Toggle Breakpoint needs a
  C++ or text editor.
- `Command::tooltip` is a function, for a button whose meaning changes ("Start Debugging", "Continue").
- newui: `clickTakesFocus()` is inherited and a view can turn it on again: a list does take the keyboard, for its arrow keys and
  Escape, and keeps it after a pick.

**TB-2 as built (2026-12-27):**
- Designer toolbar (`ide/DesignerCommandsController`), last in the tray and shown only while the active tab is a Designer: the
  surface list (Designer, Fonts), Design, Source | Toolbox, Outline and Properties | six aligns | space evenly | same width,
  height, size | z-order | Create Controller, Ask Claude.
- `designer.*` commands work on the active tab's Designer and are in the command palette. Source and the two pane toggles are safe
  for MCP's `run_command`; the ones that change the design follow the policy, like `designer_edit`.
- `Workspace(ownBar)`, `DesignerView::create(..., ownBar)`, `DesignerEditor(..., ownBar)`: the IDE passes false; the VSIX and
  testharness keep their bar. Its zoom label and "Data Flow" were placeholders and are not in the toolbar.
- The Toolbox and the Outline and Properties can be hidden; the canvas takes the room. Not kept between sessions (TB-4 keeps layout).
- Create Controller works without wiring an event first (`DesignerView::ensureController()`, taken out of `wireDelegateAs`).
- Fixed: the IDE made each Designer at 100 x 100, which shrank its Toolbox to about 60 px for good.

**TB-3 as built (2026-12-27):**
- Claude toolbar (`ClaudeController::toolbar()`), before the Designer's: Show Claude, New Conversation | Ask About the Selection, Fix
  the Selected Problem, Fix the Build Errors, Stop | the usage read-out. No `claude.*` command became safe for MCP.
- The read-out is an item kind of its own, `ToolbarItem::readout(command, ToolbarReadout{widest, text, alarm})`: a command's button
  with a text of its own, at one width so a change moves nothing. It takes the place of the planned custom view factory.
- It shows the newest 5-hour number, from the account or from Claude during a turn (`UsageTracker::readout`): "5h 93%", in the
  error color near the limit; "Usage" before the first read and once that window has reset. It never reads the account itself: a
  click opens the Usage panel, which does, and a running turn does as before.
- The commands now have an `enabled`: Fix the Selected Problem needs one selected, Fix the Build Errors a finished build with
  errors, Stop a turn, New Conversation none running. Their menu items do nothing while disabled.
- Ask About the Selection also takes the Designer's selection.

**TB-4 as built (2026-12-27):**
- View > Toolbars, and a right click anywhere on the tray: each toolbar with a check mark, and Show Text with the same list. View >
  Reset Toolbars is beside Reset Layout, and in the right-click menu. They are commands (`toolbars.show.<id>`,
  `toolbars.text.<id>`, `toolbars.reset`), so the palette has them; not safe for MCP, since they change settings.
- Kept in the user's settings as `toolbars.layout`, a line that can be edited by hand: "standard, build text, debug hidden". Its
  order is the toolbars' order. Nothing in the UI changes the order yet: that comes with dragging, later. Rows are not kept: they
  follow from the width.
- A toolbar wider than the window has a button at its end with the rest as a menu (lists as submenus). A toolbar that fits a row of
  its own goes to one first.
- Hiding every toolbar hides the tray; View > Toolbars brings them back.
- newui: only the left button clicks a Control. Before, a right or middle click on a button ran it.

Viability: Now.
- Touches `ide/` (window, commands, the build and debug areas) and one option in `DesignerView`.
- Shares menu and command registration with every lane, so its conflicts are small and frequent: land TB-0 quickly.
- TB-1's preset and target drop-downs are the Build panel's existing controls moved, not new code.

### 40. Build Installer (Windows) — *MSI built, codetools packs itself* (2026-12-29); Inno Setup, zip and signing not started

**Built:** Build > Build Installer makes an MSI with `winstaller.exe`; see `ide-plan.md`, "Build Installer".
codetools makes its own MSI that way, with the preset **Installer**. Not in the IDE: Inno Setup, zip, signing (`winstaller` can,
with `--sign-command`), and an MCP tool; no menu entry or setting offers them. Not tried: installing codetools' MSI on a clean PC.

A GUI app usually needs an installer. The IDE drives existing packagers and our own small MSI tool; no installer engine
or visual installer designer in the IDE.

**Outputs:** Inno Setup (default), plain zip, and MSI through our own tool. Velopack if a project wants self-updating;
MSIX only for the Microsoft Store. **WiX is ruled out** (user's decision: too hard to use, poorly documented).

- **Templates (with feature 34):** app projects get `install()` rules, runtime DLL collection, icon, version info and a
  CPack block.
- **Build Installer command:** build Release, run `cpack` through `build::Process`, errors in Problems, show the file.
  MCP tool after PY-1.
- **Inno Setup 7:** CMake 4.3's CPack looks only in the Inno Setup 5 and 6 folders or on PATH. Find it and set
  `CPACK_INNOSETUP_EXECUTABLE`, or offer the winget install.
- **VC++ runtime:** we build with `/MD`, so the installer must carry it (`InstallRequiredSystemLibraries`).
- **Settings page:** name, publisher, version, icon, shortcuts, file types, scope; saved through the CMake edit service.
- **Signing:** optional. Sign binaries before packing and the installer after; no credentials in project files.
- **MSI tool (`winstaller`):** a standalone command-line tool, a folder plus a short JSON5 config in, an MSI out. Fixed subset including
  COM/shell handlers and services; no custom actions or drivers. Design, signing options, milestones MS-0 to MS-4:
  `msi-tool-plan.md`.
- First test case: cpp_codetools itself (libclang, bundled Python, templates).

### 41. Remote host development (Linux, then the Mac mini) — *New* (2026-12-29); in progress

codetools on Windows pushes the open project to a Linux machine, builds it there with the problems back in the editors, runs it, and
debugs it with F5. The files stay on Windows. One small program on the host, `codetools_agent`, does the work there, over a single ssh (or
WSL) connection: no open port, no sign-in of ours. Debugging goes through DAP to the host's own LLDB, or GDB. The Mac mini comes after
Linux with the same steps. Design, security, risks and decisions: `remote-host-plan.md`.

| Step | Content | Status |
|---|---|---|
| RH-0 Connect | ssh and WSL connections, host settings, "Open terminal on host" | Built 2026-12-29, unit and GUI tests pass |
| RH-1 Agent | `codetools_agent`: messages, install and version check, what the host has | Built 2026-12-30 for Linux x86_64, unit and GUI tests pass |
| RH-2 Push | Push to Host sends what differs; Run on Host runs a Linux program built here (bob's too) | Built 2026-12-30, unit and GUI tests pass |
| RH-3 Build | Build on the host with the same presets; problems and Cancel work as here | Built 2026-12-30 for CMake, unit and GUI tests pass |
| RH-4 Run and debug | F5 and Ctrl+F5 on the host, through DAP | Built 2026-12-30: F5 and Ctrl+F5 start what was built on the host, and Linux programs built here; unit and GUI tests pass. Programs there are typed to in the Terminal panel. Core dumps there open at the crash (Debug > Open Core Dump on Host) |
| RH-5 Linux-aware editing | The host's headers and compile commands, so Linux code has no false errors | Built 2026-12-31 for Linux hosts, unit and GUI tests pass |
| RH-6 Remote folders | Open a folder that lives on the host, with a synced copy here | Designed and approved 2026-12-31 (`remote-host-plan.md`); the agent's part (RH-6a), opening, saving and merging (RH-6b), changes made on the host (RH-6c) building and debugging there (RH-6d) and git there (RH-6e) are built |

RH-0 to RH-3, in order, give the first useful result.

### 42. Profiler and performance panel — *Planned* (2026-12-30)

Run the selected program and see where its time went: hot list, flame graph, timeline, and on the code itself, with Clang explaining what is
hot. Beside it a Performance panel with live CPU and memory of the running program, and heap snapshots. Steps, branches and risks:
`profiler-plan.md`. On `master` first, for the panel's branch: `build::Process::usage()` and `dbg::Snapshot::processId`.

### 1. Never block a keystroke; layer semantics asynchronously — *Partly built*
- Lexical highlighting on a worker: built (a whole-document pass each time). Keeping one `lex::SyntaxHighlighter` per
  document (CCE-11): **stays parked** after the 2026-12-21 baseline (whole-document pass median 0.16 ms, 9.2 ms for
  the largest own file; over 10 ms only on 6,000+-line generated or vendored files). Revisit for 10,000+-line files.
- **Opening a large file costs about 1 s on the UI side** (4,153 lines: 1,082 ms; a 20-line file: 110 ms; target
  500 ms), while typing in it costs no more than in a small file. Something runs over the whole file at open
  (highlight application, folds, layout or measuring, the C++ editor's setup): profile it, then fix.
- Semantic tokens from the libclang session, overlaid when ready, keyed by document version so stale results are
  dropped: **built** 2026-12-28 (feature 26), the lines on the screen first.
- Preamble reuse: built in libclang (CCE-17). Persisting preambles to disk: `storage-and-caching.md` C1.
- Rich semantic token kinds live in this async layer, not in `HighlightKind`.

### 2. Transparency: "Why is this red?" — *Planned*
- Per-file panel: the exact compile command, include paths, defines and standard in effect, and which database or
  fallback supplied it (the I-4 lookup order).
- Files without an entry get an inferred command (`tooling::inferMissingCompileCommands`), labelled *inferred* with
  its source file. One-click copy to reproduce on the command line.

### 3. Readable diagnostics — *Planned*
- Diagnostics and notes as a tree; root cause first; instantiation stacks folded.
- Template type mismatches as a tree diff; C++20 concepts: the unsatisfied clause highlighted (the "constraints
  matrix" and "template error prism" ideas; Clang already computes it, `bluesky.md` §10).
- Decide the I-4 open question here: when libclang and the build flag the same line differently, show both.

### 4. See through macros and templates — *Partly built*
- Built: macro tree, macro bodies, inactive-code fade, template instantiation explorer.
- To build: inline peek of a macro's expansion at the use; `if constexpr` dead branch faded; inline hints for
  `auto`/deduced types and CTAD; resolved type of a template or `std::ranges` pipeline on hover (the "X-ray lens").

### 5. Build-time insight — *Partly built*
- Built: include graph, header impact ranking, unused-include prune hints (`IncludeGraph`).
- To build: **build-impact gutter** (how many TUs an edit here recompiles, from `IncludeGraph::impactOf`; the
  "blast radius" idea); `-ftime-trace` import; include cleanup and forward-declaration suggestions through the
  `clang-include-cleaner` library.

#### 5a. Structured build logs, per product (proposed 2026-12-22)

**Question (user, 2026-12-22):** should a program's build log sit under its Build Time item in the Products tab, and
can the logs be made more helpful, or visualised, to track problems down?

**Today:**
- The Products tab's Build Time node is static, from the CMake model: Sources and Links
  (`ExplorerModel.cpp`, `buildProducts`).
- A build's output is one flat line stream in `BuildSession` (`output()`, at most 50,000 lines) plus a diagnostics
  list. No line is tied to a target, a step or a time.
- Problems shows the diagnostics. The Build panel shows the raw stream.

**Answer: yes, as a structured record of the last build, not the raw text.** Raw log text in a tree is no easier to
read than in the Output panel. The win is splitting it by target and step, so each product shows its own part.

**The build record (`build::BuildRecord`, plain data, the core of everything below):**
- **Steps:** one per command the build ran (compile a file, link, a custom command, a CMake re-run). Each has its
  target, its kind, the source or output file, its start and end times, its status (ok, failed, skipped because a
  dependency failed, up to date), its own output lines, and its diagnostics.
- **Where the facts come from:**
  - **Ninja** (the IDE's `ninja-*` presets):
    - `.ninja_log` gives each output's start and end in ms, which is exact for parallel builds.
    - Ninja prints each command's output as one block after a `[n/m]` status line, so blocks don't interleave.
    - An output file maps to its target through the File API model: object files sit under
      `CMakeFiles/<target>.dir/`, and the link output is the target's artifact.
  - **MSBuild** (the `x64-*` presets): run with `-bl` and read the binary log (project, target and task tree, with
    times and messages). Failing that, parse the `N>` node prefixes and `Project.vcxproj ->` lines.
  - **bob:** the backend reports its steps itself (the bob plan's B-3 onward).
- **Kept per folder:** the last 20 records, in the folder's private state, so "slower than last time" and "was this
  failing before" can be answered.

**Run and debug from the Products tab** is built (2026-12-28, [ide-plan.md](ide-plan.md) "As built (2026-12-28)"); the build log below is not.

**In the Products tab:** under each product's Build Time, a **Last build** node beside Sources and Links, for example
"failed, 2 errors · 41 s · 12:03". Its children:
- **Errors and warnings:** that target's only, grouped by file, the first error marked (below).
- **Slowest steps:** the five longest compiles, and the link, with their times. A click opens the file.
- **Log:** opens the Build output filtered to this target's steps, where each step's lines fold under its status
  line.
- **"Skipped: <dependency> failed"** when the target never built because something it needs failed. That is the
  most common confusing case.
- A product row's detail shows the state at a glance: a red or green mark and the time.

**Making the logs more helpful (each from the record, no new tool):**
1. **The first error first.** A C++ build's later errors are often consequences of the first. Problems and the Last
   build node sort each file's first error to the top, marked "first". Errors after it in the same translation
   unit fold under it as "12 more in this file, probably follow-ons".
2. **Template and include chains folded.**
   - What gets folded: MSVC's "see reference to … being compiled" and clang's "in instantiation of" and "in file
     included from" lines.
   - How: they fold into one expandable chain under the error, shown as a stack (outermost first), each line clickable.
   - This feeds feature 3 (Readable diagnostics).
3. **Link errors explained:**
   - LNK2019 / undefined reference: the symbol is demangled (`UnDecorateSymbolName`), and the index is asked where
     it is defined. When it is in a file of another target, the IDE offers "Link X to Y?", a quick fix through
     the CMake edit service (`cmake_add_link`). When no file defines it, the declaration is found instead
     ("declared in a.h:12, never defined").
   - LNK2005 (duplicate symbol): both object files, and the targets they come from.
   - LNK1104 (cannot open file): when the file is a running program, its process name and pid ("codetools.exe is
     running (pid 4120): close it, or build into another preset"), the case seen 2026-12-22.
4. **Noise folded:** successful `[n/m] Building CXX object …` lines collapse into one progress line per target. A
   failing step's full command line is kept but folded ("show command").
5. **Why it rebuilt:** for an unexpectedly large rebuild, Ninja's `-d explain` (run on request) names the file that
   made each target out of date. Linked with the include graph's impact ranking, it shows "changing x.h recompiled
   214 files".
6. **Compared with the last build:** a step much slower than in the last records is marked (">2× slower than
   usual"). A target that newly fails after a success says which files changed between the two (from git status,
   feature 35a).

**Visualisations:**
1. **Build timeline** (the main one), in a Build Insight tab beside the Build output.
   - A Gantt chart from the record: one lane per parallel job, one bar per step, coloured by target, failed steps in
     the error colour.
   - It shows at a glance the long poles (one huge TU), idle cores, and serial links at the end. The critical path
     (the chain of steps the build's end waited on) is outlined.
   - Hovering a bar shows the step and its time; clicking opens the file or the step's log. Zoom and pan follow the
     class diagram canvas's gestures.
2. **Time per target:**
   - A `StackedBar` per target (compile, link, custom), sorted by total.
   - This is `StackedBar`'s second user, which is what qualifies it to move into newui (`ide-claude-panel-plan.md`
     §12.4).
3. **Inside one slow translation unit:**
   - The existing `-ftime-trace` import idea, for clang and clang-cl: parsing per header, template instantiation, and
     code generation, as a flame chart for that file.
   - MSVC has `/Bt+` (front end versus back end), which gives a coarse split.
   - Offered on a slow step ("Why is this slow?"): rebuild that one file with the flag, then show the chart.
4. **Target graph:** targets and their links as boxes in build order. Failed ones are red, and ones skipped because
   of a failure are grey with a line to the cause. The class diagram canvas can draw it.

**Steps:**

| Step | Content |
|---|---|
| BI-0 | `BuildRecord` from Ninja (`.ninja_log` + the block-per-command output + the File API mapping); kept per folder; unit tests on recorded logs (success, a compile error, a link error, a skipped target, a cancelled build) |
| BI-1 | Products tab: Last build under Build Time; product row state; the Build output filtered per target with steps folded |
| BI-2 | The helpers: first error first, chains folded, LNK2019 / LNK2005 / LNK1104 explained (with the add-link quick fix), noise folded |
| BI-3 | Build timeline and time per target (`StackedBar`) |
| BI-4 | MSBuild through `-bl`; "Why it rebuilt" (`-d explain`); comparison with past builds; `-ftime-trace` / `/Bt+` per file; the target graph |

**Tests:**
- Unit: the record from captured Ninja and MSBuild outputs; target mapping when parallel steps finish out of order;
  first-error ordering; chain folding (MSVC and clang samples); link-error parsing and demangling.
- GUI: a build of a fixture with a compile error in one target shows Last build "failed, 1 error" under that
  product only, and "Skipped" under one that depends on it; the timeline shows one bar per step.

Viability: Now for BI-0 to BI-3 (Ninja is the IDE's own generator, the File API model exists, the build session
captures everything already). BI-4's MSBuild binary log needs its reader (a documented format; the
`MSBuild.StructuredLogger` reader is .NET, so a small C++ reader of the parts used).

### 6. Safety by default — *Planned*
- `-Wdangling` and `lifetimebound` warnings and selected `bugprone-*` checks on by default.
- Static Analyzer on demand for the current function, path shown ending where the value dies. Same engine as the
  ownership tracing in `nextgen-editor-plan.md` Phase 3 and `bluesky.md` §11–§13 (spikes verified).

### 7. Safe modernization and refactoring — *Partly built*
- Built: rename and the class edits (multi-file, one undo, review strip).
- To build: clang-tidy `modernize-*` fixes and Transformer refactors through the same class-edit path (diff
  preview, one undo).

### 8. Predictable index — *Partly built*
- Built: `projectindex` with per-root cache, unsaved buffers, members and references.
- Built 2027-01-02: **header bodies are not parsed** (`detail::IndexSession`, `src/clangunit.h`; `clang_indexSourceFile` with
  `SkipParsedBodiesInSession`). About a third less time and 20 to 40% less peak memory (`benchmarks.md`, "Index without header
  bodies"); no reference is lost, and those inside unused templates are now found. Project headers are indexed on their own, with bodies.
  STL and Windows bodies are never parsed, except those Clang needs (`constexpr`, deduced return types). Other libraries' headers
  on a plain `-I` path (newui, LLVM) are parsed once per worker, not never. Files with a missing include or unsaved text are parsed in full.
- To build: two-tier index (dynamic + sharded background), memory cap, visible "indexing N of M". SQLite
  persistence is parked (SE-23). Caching detail: `storage-and-caching.md` Part 1.
- **Benchmark baseline (2026-12-21/22):** the index scales well across workers (4 → 8 threads ×1.90, 8 → 15 ×1.40 on 8
  cores; keep the default of all threads but one), but each file costs about 5 s on one worker, twice the editor's
  first parse, because it compiled every inline function body in every header (no longer, see above). This repo's 832 files: 645 s cold, 686 MB after, 3.5 GB peak (140–220 MB per worker).

### 9. Call and type hierarchies — *Planned*
- Incoming/outgoing calls (the index's call references); override chains (CL-0 has bases/derived).

### 10. Typed find-references — *Built* 2026-12-27 (features 21 and 21b)

**Find references and rename as built.**
- **One interface** (`LanguageController::references`, `prepareRename`, `rename`; plain data in `SymbolQueries.h`), answered
  off the UI thread. bob: the shared `BobService`. C++: `CppSymbolQueries` on a worker, the open session for the
  symbol under the caret, then the project index, with files that have unsaved edits read again. Locals and parameters come from
  their function in the open file. A virtual method and its overrides are one symbol.
- **References panel** (beside Problems): by file, each line with its kind and the name marked; a filter by kind; Enter or a click
  goes there, F8 / Shift+F8 step. A new search replaces the last one unless it is pinned.
- **notSearched is always shown**: files the index hasn't read, macros and templates for C++; bob's own list for bob.
- **Rename**: Enter applies, Shift+Enter lists the changes in the panel first with "Apply rename", Escape cancels. A refusal keeps
  the box open with the reason and where. Applied through `ClassEdits` (one undo step, closed files edited in the
  background, not saved), then its compile check, which reports new errors and undoes nothing.
- **Refused for C++**: a name that isn't valid or is taken, a macro, a symbol declared outside the folder or in a system header.
- **Elsewhere**: `find_references` / `rename_symbol` (MCP), `codetools.references` / `codetools.rename` (Python), the class view's
  rename for bob.

**Format document and quick fixes as built.**

- **Format Document** Shift+Alt+F, **Format Selection** Ctrl+K Ctrl+F (a chord; `Command` has `secondKey`): Edit menu, editor context
  menu, palette (`ide/FormatController`). clang-format itself is behind `cpptools_codegen/formatting.h`, `NativeEditControls/CodeFormat`
  turns it into UTF-16 edits, `CppEditor::formatNow()` / `formatLater()` (over 200K characters: a worker, dropped if the text changed) make
  them as one undo step with the caret and selections on their code and the caret's line where it was on the screen.
- As the clang-format tool, includes are sorted too. Over 400 changes are joined into 400 edits, to keep a big file fast.
- Style: the `.clang-format` / `_clang-format` above the file, else `editor.formatFallbackStyle` ("none"). One that doesn't parse is
  shown with its file and line and nothing is formatted. bob, CMake, Python and plain text aren't formatted: the items are off and their
  text says why (menu items have no tooltips).
- `editor.formatOnSave` (off): every save path goes through `DocumentsController::onBeforeSave`. A file over 200K characters is saved at
  once, formatted on a worker and saved again. Per language: not done.
- MCP `format_document {path, lines?}`, Python `codetools.format(path, lines=None)`.
- **Quick fixes**: `cpptools::Diagnostic::fixes` (its own and each note's; hints of one fix are joined into one range). Shown C++
  diagnostics are now rows in Problems (tool `clang`), and one the compiler also reported on that line stays one row, with clang's fixes.
  `Session` passes `-fspell-checking` (libclang leaves it out): no measurable cost per reparse. clang 23 suggests names in most places but
  not for a member after `.` or `->`.
- `build::FixIt` columns are UTF-16 now, and it keeps the lines it was made for: a fix whose lines changed isn't offered.
- Ctrl+. has "Fix all N like this in the file" (same option and message but for the quoted names, one fix each), one undo step; and "in M open files" when other tabs have some, one undo step in each.
- A light bulb in the margin (`newui::GutterMarkKind::Suggestion`) on every line on the screen with a fix; clicking it opens that line's menu. A breakpoint on the line
  hides it. While it shows, a click there doesn't set a breakpoint (F9 does).
- `list_problems` and `codetools.problems()` include the open files' live problems, fixes with their range; a fix is applied with
  `edit_document` (there is no separate tool).
- Not built: "Fix all" in files that aren't open. Only open files are parsed for problems, so there is nothing to fix from.

**Names by meaning, Ctrl+click and Switch Header/Source as built.**

- **What a name is** comes from the open libclang session on the overlay pass (`cpptools::Session::semanticTokens`, `semantictokens.h`): 15 kinds
  (namespace, class, enum, enumerator, alias, template parameter, concept, function, method, field, local, parameter, global, macro,
  label) and 5 modifiers (declaration, readonly, deprecated, static, virtual). A constructor is a method; a `const` method and a
  reference to const are readonly.
- A cursor walk, not `clang_tokenize` + `clang_annotateTokens`: faster on whole files, and annotateTokens leaves names in macro arguments
  unknown and labels `size_t` in `std::size_t n` as `n`. Times: [benchmarks.md](benchmarks.md#names-by-meaning-2026-12-28-feature-26).
- Macros come from the preprocessor pass every overlay runs (`MacroAnalysis::names`). For the first lines given, before that pass, the
  names it found last time are used.
- Stored as a second `TokenRuns` in newui's `TextControl` (`kParserTokens`, 8 bytes a name), drawn over the lexer's. An edit drops the
  names it touches; the rest move along. Given in stretches of 64K characters, the ones on the screen first, at most 5 ms at a time.
- **Colors** are in Fonts and Colors, "Names (C++, bob)" (a row per kind and modifier, dark and light). Fields, parameters, macros and
  namespaces have one built in; the others look as the lexer colors them until one is set. `editor.semanticHighlighting` (on) turns the work off. Off above 8 MB, as diagnostics are.
- **bob** (2026-12-28): `Workspace::semanticTokens` (bob `docs/tooling.md`), or the request of that name to `bobc --serve`, asked each time bob has checked a document,
  so also when a module it imports changed. The same storage, colors and option as C++, bob's kinds in ours (`bobsymbols::toSemanticTokens`): a record is a class, a protocol
  a concept, a message a method, a constant a read-only global, a module a namespace; a message sent to a type is static, abstract is virtual. `mutating` has no mark yet.
  With a syntax error the lines that didn't change keep their colors. A `bobc` from before the request leaves the names to the lexer. The lexer now has `generic` and `requires` as keywords.
- **Ctrl+click** goes where F12 does, at the button's release, so a Ctrl+drag still selects. With Ctrl held over a name that has a
  definition it is underlined, with the hand cursor (`CppEditor::onLinkAsked` / `showLink`). An `#include`'s file name opens the file,
  with F12 too. C++ and bob.
- **Switch Header/Source** (Alt+O, Edit menu, context menu, palette; `HeaderSource.h`, `GoToController`): a source's header by name (the
  one it includes, if several), else the one that declares most of what it defines; a header's source by what it defines, else by name. When
  that doesn't settle it, a quick pick. Off for other languages.

**Go to symbol and find in files as built.**
- **Quick pick** (`QuickPickController` / `Model` / `View`): one popup for any `QuickPickProvider`, which adds items whenever it has
  them; the selected one stays selected. `FuzzyMatcher` ranks them (letters in order; word starts, humps and short names first).
  300 rows, then "more...". Closing it gives the keyboard back to the editor it came from.
- **Ctrl+Shift+P**, the command palette (2026-12-27): every command under its menu's name with its key, the last ones run first (until the IDE
  closes). Commands that can't run now aren't listed; the bottom line counts them. A command without a menu item needs
  `CommandsController::setLabel()` to be listed.
- **Ctrl+Shift+O**: the open C++ session's own outline (`cpptools::Session::outline`) or bob's; moving the selection scrolls the
  editor, Escape scrolls it back. **Open Folder moved to Ctrl+Alt+O.** Grouping by kind ("@:") isn't built.
- **Ctrl+T**: the project index (each symbol once, at its definition when it has one) and the outline of every document bob has. The
  index holds no enumerators and no macros, so they aren't found here; Ctrl+Shift+O has the file's enumerators. While files are still
  being read the bottom line says so; the list doesn't grow by itself, open it again.
- **Ctrl+P**: the folder's files, the ones with a tab first.
- **Ctrl+Shift+F** (the terminal keeps its own): a box above the References panel; matches stream into its list, F8 steps, Pin keeps
  them. Open documents are searched in their editors' text. It skips what the explorer skips, names starting with a dot, binary
  files, links, and files over an option's size (16 MB), and says how many. It stops at 10,000 matches, or 2,000 in one file.
  Escape stops it.
- **Regular expressions** are `std::regex`'s ECMAScript, a line at a time; ignoring case folds ASCII letters only. The editor's own
  find bar has none.
- **Replace all**: Enter replaces, Shift+Enter lists the changes first. One `ClassEdits` undo step, closed files too, nothing saved.
  It is refused when the search was cut short or a file changed meanwhile.
- **Elsewhere**: `workspace_symbols` / `search_files` (MCP, read-only), `codetools.workspace_symbols` / `codetools.find_in_files`
  (Python).
- Times: [benchmarks.md](benchmarks.md#find-in-files-2026-12-27-feature-25).

### 11. Structural search — *Deferred* (CCE-23)
- Clang AST matchers (clang-query engine), saved queries per project. Revisit after features 20–28.

### 12. Class layout view — *Planned* (`nextgen-editor-plan.md` Phase 1, SE-14, CV-02: one item, three names)
- Size, alignment, offsets, padding holes, vptr, from `ASTRecordLayout`; "reorder to minimize padding" through the
  class-edit path.
- Add: the MS-ABI vtable layout (`MicrosoftVTableContext`, same library) and a static cache-line **"layout risk"**
  flag (fields that straddle 64 bytes). Not real cache-miss data: see the register.

### 13. Code-bloat view — *Partly built*
- Built: COMDAT sizes per instantiation from the `.obj` files. To build: rank by emitted size across the target;
  the config selector (ide-plan table: "still open").

### 14. Constant evaluation on hover — **Built** 2026-12-28, part of feature 23.
- `clang_EvalResult` on `const`/`constexpr` variables and the enumerator's value, in the hover's facts line (`src/parser.cpp`
  `factsOf`). Not the value of any expression under the pointer, and not strings.

### 15. Build-configuration switcher — *Partly built*
- Built: inactive `#if` fade for the current flags. To build: switch configuration (preset, Debug/Release, later
  platform) and re-highlight and re-diagnose; matters for the Mac/iOS and Linux ports.

### 16. Declaration/definition sync — *Partly built*
- Built: Change Signature, add/delete member with definition, Implement/Override (CL-3b/3c).
- To build: the same from a text edit of a signature in the header (offer the sync), "generate missing
  definitions" for a class.

### 17. Unified build + live diagnostics — *Partly built*
- Built: build problems in the editors and Problems, per preset (I-4).
- To build: mark problems found by only one side; that gap points at wrong compile commands (feature 2).

### 18. Overload resolution explainer — *Research*
### 19. C++20 modules — *Deferred* until a target codebase uses them (module lenses: see the register).

## Next-gen ideas register

Every idea from the vision and research docs, so none is lost. Sources: **VIS** `Next-Generation C++ Code
Visualization Editor-plan.md` (and `c++code-viz-plan.md`), **BS** `bluesky/bluesky.md`, **NGE**
`nextgen-editor-plan.md`, **UI** `nextgen-UI-design-C++-editor.docx`, **STO** `Storing C++ code.docx`, **DES**
`bluesky/designer-plan.md`, **MM** `bluesky/marking-menu-design.md`.

Viability: **Now** (current stack, no new subsystem), **Bigger** (current stack, whole-project or new consumer code),
**Research** (a spike first), **Not as stated** (with the cheaper version that is kept).

| Idea | Source | Viability | Lands in |
|---|---|---|---|
| Class / inheritance / collaboration diagrams | VIS 2.1 | Built | CL-2 |
| Smart-pointer / ownership arrows between classes | VIS 2.1 | Built (relationship badges) | CL-4 |
| Struct padding byte map + reorder action | VIS 2.5, NGE P1 | Now | Feature 12 |
| VTable layout tree | VIS 2.5, BS §10 | Now | Feature 12 |
| Cache-miss coloring | VIS 2.3 | Per function: possible, through ETW hardware counters. Per field: not. Kept: static "layout risk" flag | Features 42, 12 |
| CFG gutter ribbon (+ complexity, dead blocks) | VIS 6, NGE P2 | Now | M5 (CV-03..05) |
| Ownership / leak tracing in one file | BS §11, NGE P3 | Now (spike verified) | Feature 6, M5 |
| Cross-file ownership tracing | BS §12 | Bigger (CTU plumbing) | M5, after §11 |
| UML-style ownership flow (class → method → branch) | BS §13 | Bigger (new checker code) | M5, after §11 |
| Lifetime flow indicators (underlines for scopes, moves, dangling) | UI | Now, as the rendering of feature 6's results | Feature 6 |
| What-if value pinning | BS §14a | Bigger (same engine, new checker) | Later |
| Symbolic loop stepping ("loop scrubber") | BS §14b | Bigger (spike verified `unroll-loops`) | Later |
| X-ray lens: resolved types of templates / ranges | VIS 2.2, BS §10 | Now | Features 4, 23 |
| Ghost layer: macro expansion, `if constexpr` branch | VIS 2.4 | Now | Feature 4 |
| Ghost layer: unroll a generic template with no instantiation | VIS 2.4 | Bigger | Feature 4, later |
| Concepts / constraints matrix; template error "prism" | VIS 2.4, UI | Now (Clang computes it) | Feature 3 |
| Include minimizer (fade unused, suggest forward decls) | VIS 2.6 | Partly built (prune hints) | Feature 5 |
| Blast radius / build-impact gutter | VIS 2.6, UI | Now (`IncludeGraph::impactOf` exists) | Feature 5 |
| Namespace and include treemaps | VIS 2.1 | Bigger (whole project; data in the index) | After feature 8 |
| Missing `#include` → add the library to the target ("manifest portal") | UI | Now: CMake edit service + File API include dirs | New feature 29, with 28 |
| Semantic folding (getters/setters, long template heads as pills) | UI | Now (folding + TextInlay NF-43) | New feature 30 |
| TODO / custom markers attached to declarations | STO | Now (comments mapped to decls; tags) | SE-15 |
| Ranges pipeline shown as chips | UI | Research (UX); data is the X-ray lens | Later |
| Unified `.h` + `.cpp` view, aligned split | UI | Bigger: needs ide-plan open question 3 (editors in the view tree) | Later |
| Inline peek / nested "portal" of a definition | UI | Bigger: same dependency; feature 20 first | Later |
| Header "mirroring rail" beside the `.cpp` | UI | Now-ish (minimap exists) | Later |
| Code-bubbles / zoomable canvas of functions | VIS 2.2 | Research (the diagram canvas and Blend2D zoom are a base) | Later |
| File "cluster carpet" from co-edits / git history | UI | Research; needs git integration (feature 35) | After 35b |
| Module lenses (export halo, import grafting, module graph) | UI | Deferred with feature 19 | Feature 19 |
| AI ghost text / suggestions as AST blocks | UI | Research; belongs to the Claude panel track | Claude panel, after C-7 |
| Time-travel gutter scrubber, live memory HUD | VIS 2.3, BS §9.2 | Research: separate stack; first move is a spike of the TTD Replay SDK | Debugger track |
| Flame-graph gutters, live profiling heatmaps | VIS 2.7, UI | Planned (`profiler-plan.md`) | Feature 42 |
| Thread contention ribbons / concurrency timelines | VIS 2.7, UI | Planned: the timeline, from our own ETW collector (PF-6) | Feature 42 |
| Marking (pie) menus | MM, `pie menu.docx` | Now; design done, nothing built, **not in the tracker** | Designer track |
| Designer surfaces: Frame Map, Data Flow, Animations, Resources, Templates | DES | Tracked (DW-01..11) | Designer track |
| Figma → newui JSON5 layout compiler | `figma-*-plan.md` | Bigger, standalone tool; **not in the tracker** | Designer track |
| JSON5 / UI hierarchy diff visualizer | `ui-json5-diff-visualizer-plan.md` | Now (`lex` json5 diff exists); **not in the tracker**. Useful for `.newui` changes in Claude turn summaries | Designer / Claude panel |

### New ideas (2026-12-21, not from earlier docs)

Picked because they build on parts that already exist. Top three for value per effort: the assembly view, GoogleTest
integration, live project checks.

| Idea | Builds on | Viability | Lands in |
|---|---|---|---|
| **Assembly view for the function at the caret** (in-editor Compiler Explorer): compile with the real command (`cl /FA`, `clang -S`), map lines both ways | compile flags (I-4), `build::Process` | Now | New feature 31; pairs with 12 and 13 |
| **GoogleTest integration**: discover with `--gtest_list_tests`, run/debug from the gutter, failures in Problems at the failing line | RunController, DebugController, DiagnosticParser | Now | New feature 32 |
| **Live project checks**: `CLAUDE.md` rules (braces, no `std::min`, `std::size_t` indices, newui ownership) as AST matchers shown while typing; a `.codetools` file for any project's own rules | `checkViewOwnership.py`, the hooks, `cpptools_analysis` | Now | New feature 33; same engine as 11 |
| **Change marks against the last commit (git)**: gutter bars, per-hunk diff and revert | ide-plan "git status" (Later) | Now | Feature 35a |
| **Local history**: timed snapshots per file, separate from git | DocumentTabs, `.codetools\` | Now | IDE track |
| **Address Sanitizer launch option**: MSVC ASan reports into Problems, stacks mapped to source | Launch Settings (I-5), DiagnosticParser | Now | Debugger track; complements feature 6 |
| **Crash triage**: keep the dump, run `!analyze` through dbgeng, "Fix with Claude" at the faulting line | `debug.openDump`, C-4 entry points | Now | Debugger + Claude panel |
| **Array / image visualizers while paused**: a buffer as a plot or bitmap (Image Watch style) | `ValueModel`, `MemoryReader` | Bigger | Debugger track |
| **Sampling profiles from ETW (`wpr`)**: hot functions mapped to source | Windows' built-in recorder, no third-party SDK | Planned (`profiler-plan.md`) | Feature 42 |
| **Claude in a git worktree**: larger agent tasks edit and build in a worktree, return as a reviewable diff | MCP tools, C-3 turn summary | Bigger | Claude panel, after C-7 |
| **"Write a test for this" loop**: Claude writes, builds and runs the test through MCP until it passes | MCP build tools, feature 32 | Now, once 32 exists | Claude panel |
| **Declaration-level C++ diff**: a moved function shows as moved, not rewritten | project index (CL-3a extents), like `lex` json5 diff | Bigger | Claude turn summaries, review |
| **Remote build on the Mac mini**: run the build there, problems back in this IDE | `build::Backend` (B-0), DiagnosticParser (clang format) | Research | Ports (Mac/iOS) |
| **Hot reload of a running program** | Live++ shows it works on Windows | Research: integrate before building | Later |

## Proposed sequencing

**Status 2026-12-29.** Done from the table below: creating things (34), Python scripting (37), the M4
language core apart from feature 2 (20–28 and 1's semantic layer), toolbars (39), terminal (38), git (35a–35c), ports
step 1 (36). In progress: installers (40). Suggested next, in order: the index change and an LLVM benchmark run
(feature 8; "Where we are", gaps 1 and 2), clang-tidy on save (feature 6's first part, into the built quick-fix path),
the debugger UI over what the engine already does, then M5 starting with class layout (12).

Proposal for `ide-plan.md`; to be decided. It puts the basics ahead of the analysis views that were proposed as
milestone 4 on 2026-12-15, since those views land better in an editor people already navigate in.

| Milestone | Features | Why |
|---|---|---|
| **Now, first: creating things** (raised 2026-12-22) | 34: NP-0 New File, NP-1 Add Target, NP-2 New Project, then NP-3; NP-4 after PY-1 | The user found it missing in daily use; small, and touches no other lane's files except menu registration |
| **M4 first: Python scripting** | 37 (PY-0 to PY-4, all built 2026-12-23) | The user wants it soon; reuses curvy's; PY-1's host interfaces also serve MCP and M4 |
| **M4: C++ language core** | 20–28 (navigation, completion, hover, search, format, quick fixes), 1 (semantic layer), 2 (transparency) | Table stakes; data already exists; measure on LLVM as it goes |
| **M5: analysis views** (was "milestone 4" in ide-plan) | 12 (layout + vtable), CFG ribbon, 6 (safety + ownership tracing), 3, 4 | `nextgen-editor-plan.md` order: layout → CFG → ownership |
| M6: project-scale | 5 (build impact, include-cleaner), 8 (two-tier index), 9, 15, 17, 13, 29 | Needs the index work and stable parsing |
| M7: refactoring and search | 7 (tidy fixes), 16, 11, 30 | Builds on the class-edit path |
| Quick wins, any time | 31 (assembly view), 32 (GoogleTest), 33 (live project checks) | Cheap, mostly independent of the milestones |
| Toolbars, soon | 39: TB-0 first (small, touches shared command registration), then TB-1 to TB-4 | Asked for by the user 2026-12-22; the Designer's bar moves into it |
| Terminal, soon | 38: TM-0 to TM-2 any time; TM-3 (Claude's shell) after PY-1 | Unblocks Claude running tests and scripts in view; the user's shell in the IDE |
| Git | 35: 35a to 35c **built** 2026-12-28/29; the rest is listed at the end of feature 35 | On demand |
| Ports (Linux, then macOS) | 36: newui branch merge, headless Linux, editors into the view tree, IDE window, debugger (41's `DapSession`), GUI driver | Steps 1–3 can run alongside M4; editors into the view tree helps Windows too |
| Installers | 40: template install rules with 34, then the Build Installer command (Inno, zip); settings page later | Small once 34 exists |
| `winstaller`, the MSI tool (own repo, any time) | 40: MS-0 to MS-3 in `msi-tool-plan.md`; MS-4 connects it to the IDE | Independent of the IDE until MS-4 |
| Research, demand-driven | 18, 19, the register's Research rows | Spike first |

### Parallel work (2026-12-21)

Four lanes can run at once on separate branches (git worktrees, one Claude Code session each): they touch different
files, or a different repo.

**Status 2026-12-29:** lanes 1 and 2 are done. Lane 3 has its feature 34 part done, the rest is open. Lane 4 is open.

| Lane | Work | Files / repo | Start | Must land before |
|---|---|---|---|---|
| **1. Scripting** (main line) | 37: PY-0 → PY-3 | New `src/scripting/`, console panel, Python CMake, `lex` Python lexer; PY-1 refactors `ide/Mcp*.cpp` | **Done** 2026-12-24, PY-4 too | Anything that adds MCP tools |
| **2. newui branch merge** | 36 step 1: newui `cpptools` + `linuxport` + `macport` | **The newui repo** | **Done** 2026-12-27, all in newui's `main` | cpp_codetools moving to the merged branch (a short adaptation branch after, mostly newui's text API changes) |
| **3. Self-contained new code** | 34 first (NP-0 New File, NP-1 Add Target, NP-2 New Project, NP-3 templates; priority raised 2026-12-22); COFF → LLVM object library; 36 step 2 pieces (`process.cpp` on POSIX, MCP pipe → Unix socket, CMake guards); doc and tracker drift fixes | `src/cmakemodel`, templates, `src/analysis/coffobj.cpp`, `src/build/process.cpp`, `src/mcp/pipe.cpp` | 34 **done** 2026-12-24 (NP-0 to NP-4); the rest now | — (34's MCP tool after PY-1) |
| **4. Editors into the view tree** | `ide-plan.md` open question 3; 36 step 3 | `NativeEditor` and its four subclasses, `DocumentTabs` | Now | Every editor feature: 20–28 in the editor, 35a's gutter |

Later, also separate: the ports' debugger (feature 41's `DapSession` with a local adapter),
`GuiDriver` on the automation socket (`guitest/` only, after lane 2), running the benchmarks (any time; before and after
lane 4 in particular).

**Keep serial:**
- **Editors:** lane 4 → M4's editor features → 35a's gutter. In parallel, every merge collides in `CppEditor` and
  `DocumentTabs`.
- **MCP layer:** done with PY-1; new tools are written against the host interfaces.
- **newui text APIs:** lane 2's cpp_codetools adaptation has landed, so lane 4 no longer waits for it.

Shared files between lanes: the root `CMakeLists.txt` and menu/command registration in `ide/` (small, quick conflicts).

Other tracks continue on their own plans: bob B-3 onward (needs bobc work), Claude panel C-7, CL-6, the debugger
leftovers (watches, function breakpoints, data tips, shared MCP mode, and a host program for DLL targets, feature 34),
the Designer.

## Decisions (unchanged from 2026-12-17)

### Index format: our own
- Keep `src/projectindex.cpp` (libclang, keyed by an FNV-1a hash of compile arguments plus file content); extend it.
  No clangd index compatibility.

### Scale target: professional codebases
- **Primary benchmark: LLVM/Clang itself.** **Stretch: Chromium-class.**
- Two-tier index; shards keyed by content + compile command; headers indexed once; background indexing at low
  priority; Release-build benchmark recorded (time to first semantic highlight, reparse latency, completion latency,
  index RAM).

### Clang integration: libclang + libtooling split, clangd as reference only
- **libclang** — `parser.cpp`, `projectindex.cpp`, `compileflags.cpp`, `delegatebindings.cpp`. Features 20–28 and 1
  stay here.
- **Clang C++ APIs** — `cpptools_analysis` (macros, templates), `cpptools_codegen` (incl. `clangFormat`). Needed for:
  diagnostic notes as a tree (3), Static Analyzer (6), `ASTRecordLayout` / vtables (12), CFG, Replacements /
  Transformer (7), clang-tidy and include-cleaner as libraries.
- **clangd: not linked.** `TUScheduler`, preamble handling and background index are the reference design.
- **Pinned: LLVM 23.1.2** (from-source, `/MD`, `CPPCODETOOLS_LLVM_ROOT`). Keep Clang C++ calls behind a thin layer.

### Default diagnostics and clang-tidy
- A project's `.clang-tidy` wins. Default on-the-fly set: `bugprone-*` (minus noisy ones), `performance-*`, selected
  `modernize-*` (`use-override`, `use-nullptr`, `use-emplace`, `loop-convert`), `misc-include-cleaner`,
  `-Wall -Wextra` + `-Wdangling`. Off: `readability-*` naming, trailing return type, most `cppcoreguidelines-*`, vendor
  sets. Never on-the-fly: Static Analyzer. Slow checks run on save.

## Pain points targeted

**Ecosystem (isocpp.org surveys 2023–2026):** library management (~47% major pain, 2023; out of scope beyond
feature 29), build times (~43%), CMake/project setup, memory/lifetime safety, migrating to newer standards.
**IDE-level:** keystroke lag and re-indexing, missing diagnostics, false errors from wrong flags, template error walls,
opaque macros, index memory.

## Out of scope (for now)
- Package/library management, beyond feature 29 and showing which dependency a header came from.

## Risks and notes
- Owning what clangd solves: TU scheduling, cancellation, memory. Study clangd before designing feature 1's scheduler.
- Async results must be version-stamped against the text.
- Headers with no primary TU are the hardest case for features 1, 2 and 22.
- Completion latency on LLVM is the riskiest number in M4; measure it in the first week. On this repo (2026-12-21):
  461 ms median with the session's options (target 100 ms); 47 ms with `CacheCompletionResults`, which makes every
  reparse 4.3× slower. Hence feature 22's separate completion translation unit. Measured 2026-12-22: a request right
  after an edit, with no reparse, costs the same (46 ms median), so that unit answers at once and refreshes only when
  idle. Open: `templateanalysis.cpp` still takes 250 ms with the cache.
- Benchmarks: `bench/` (`cpptools_bench`, `codetools_bench_gui`) and `tools/bench/run_bench.ps1`, described with
  proposed targets in [benchmarks.md](benchmarks.md) (2026-12-21). Run them before and after each M4 feature.

## Docs and tracker drift found 2026-12-21

Fixed 2026-12-29 where struck through; the rest is open.

- ~~`CLAUDE.md` and `README.md`~~ (rewritten; with a [user guide](guide/README.md) and [design docs](design/README.md)): `CLAUDE.md` (Build) and `docs/README.md` still say LLVM **19.1.0** and the binary release; `CMakeLists.txt` uses
  the from-source **23.1.2**. README also still says there are no real compile flags, nothing links newui, and 9 tests.
- `bluesky/project-tracker.xlsx` (Summary snapshot 2026-09-19) is behind the plan docs: BOB-02 says Not Started (B-2
  built); BOB-01 In Progress (B-1 built); F-05 and KG-10 are superseded by CCE-16 and the project index; CCE-18 was
  decided 2026-12-15; SE-06/07/08/10 predate the IDE explorer and the CMake edit service; no rows for marking menus,
  the Figma compiler, the JSON5 diff visualizer, features 20–40, or the 2026-12-21 new ideas.
- `ide-plan.md` open question 3 (editors in the view tree) was to be decided during I-0 and is still open; the unified
  `.h`/`.cpp` view, inline peek and the Linux/macOS ports (feature 36) depend on it.
- Duplicates: `Next-Generation C++ Code Visualization Editor-plan.md` and `c++code-viz-plan.md` are in both `docs/`
  and `bluesky/`; `figma-layout-plan.md` and `figma-layout-plan-v1.md` overlap.
- ~~Superseded notes~~ (added): worth a "superseded by" line at the top: `vsix-plan.md`, `integrate-claude-plan.md` (by
  `ide-claude-panel-plan.md`), `solution-explorer-plan.md`'s VS host parts (by the IDE explorer).
