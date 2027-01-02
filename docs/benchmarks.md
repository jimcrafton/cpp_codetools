# Benchmarks

*Added 2026-12-21.* Numbers for the decisions in [feature-roadmap.md](feature-roadmap.md): whether to keep a
highlighter per document (tracker CCE-11), whether code completion (feature 22) is fast enough as the session parses
today, how the project index scales toward LLVM, and whether the editor keeps up with typing in large files.

**Against VS Code and Visual Studio** (memory, opening and typing with 2, 10 and 50 MB files):
[large-files.md, "Where it stands against the others"](large-files.md#where-it-stands-against-the-others), with what can and cannot be compared. That file also has
the before and after figures of each large-file fix, the latest from 2026-12-26 (large-file mode, memory). "Page down"
results below are from before that key did anything, so they mean nothing.

Two programs, in `bench/`:

| Program | What it measures | Needs |
|---|---|---|
| `cpptools_bench` | Lexing/highlighting, libclang (parse, reparse, completion), the project index | A source tree and a build folder with `compile_commands.json` |
| `codetools_bench_gui` | The editor in the real IDE: open, typing, Enter, Backspace, page down, Ctrl+End/Home, process memory | Windows, `CPPTOOLS_GUI_AUTOMATION=ON`, a desktop nobody is using while it runs |

`tools/bench/run_bench.ps1` builds (with `-BuildFirst`) and runs both on this repo and, if given, on an LLVM tree, and
puts every result in `bench-results\<date-time>\`.

## Running

Use a **Release** build: both programs warn on a Debug build, and its numbers mean little.

```powershell
# This repo only (configures out\ninja\ninja-release with compile_commands.json if needed):
.\tools\bench\run_bench.ps1 -BuildFirst

# Plus LLVM:
.\tools\bench\run_bench.ps1 -LlvmSource D:\code\llvm-project -LlvmBuild D:\code\llvm-project\build-ninja

# No GUI part (it takes over the mouse and keyboard while it runs):
.\tools\bench\run_bench.ps1 -SkipGui
```

**LLVM's build folder** must hold `compile_commands.json`. A Visual Studio generator build does not write one; configure
a Ninja build with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` and the same options as your LLVM build. Build it (at least
the tablegen targets) so the generated `.inc` headers exist; otherwise many files parse with errors, and the clang
phase flags them (`filesWithErrors`, and `[errors: check the flags]` per file).

**The index on LLVM** indexes 300 translation units by default (`-LlvmIndexLimit`, 0 for all). The full index takes
hours; the rate (files/s) and memory at 300 are enough to extrapolate.

Running a program directly:

```
cpptools_bench --source <tree> --build <folder with compile_commands.json> [--label name] [--phase lex|clang|index|all]
               [--lex-limit N] [--keystrokes N] [--clang-files N] [--index-limit N] [--threads N] [--skip folder]...
               [--out results.json]
cpptools_bench --source <tree> --build <folder> --emit-flags <file> <compile_flags.txt>
codetools_bench_gui --file <large file> [--small <file>] [--flags <compile_flags.txt>] [--keystrokes N] [--key-gap-ms N]
                    [--pages N] [--settle-ms N] [--exe <codetools.exe>] [--no-control] [--label name] [--out results.json] [--unattended]
```

Run one `--phase` per process when memory matters (the script does): peak memory is per process.

## Profiling

Where the time goes, by function: `tools/profile/profile_ide.py`. The last results are in [large-files.md](large-files.md#where-the-time-goes-2026-12-26).

```powershell
# Once: Release with debug info, in out\ninja\ninja-profile, from a VS developer prompt. ninja-release's flags stay as they are.
cmake --preset ninja-profile -DCPPTOOLS_GUI_AUTOMATION=ON
cmake --build out\ninja\ninja-profile --target codetools

python tools\profile\profile_ide.py open 10mb       # opening until quiet; sends no input
python tools\profile\profile_ide.py typing 10mb     # 3 x 40 letters, 33 ms apart, at the top; takes the mouse and keyboard
python tools\profile\profile_ide.py report out\profile\<folder>      # the tables again

# The functions and their lines, without xperf (target codetools_profile). --inlined: inlined functions on their own; --by total; --json;
# --hide-system: time in Windows and the C++ libraries is that of the function that called them
out\ninja\ninja-profile\codetools_profile.exe report out\profile\<folder>\recording.diagsession
# One program's part of it, to keep: a few MB at most, needs no PDB, and report reads it in a moment
out\ninja\ninja-profile\codetools_profile.exe convert out\profile\<folder>\recording.diagsession --out typing.ctprofile
```

It needs Visual Studio (its `VSDiagnostics.exe` records, without administrator rights; `wpr` needs them), the Windows Performance Toolkit (`xperf` turns the
recording into text, with the symbols of the build's PDB), and `pip install pillow psutil`. A recording is about 130 MB, in `out\profile\`, not in git; its `recording.diagsession`
opens in Visual Studio too. The files and the typing are those of `editor_bench.py`, whose "picture is final" figure this explains; `codetools_bench_gui` cannot be told to do that step only.

**Looking at a profile** (2026-12-30): a made-up one of 2 million samples, 200,000 places in the call tree and 5,000 functions, in a Release build, by
`profile_tests --gtest_filter=*TwoMillion*`. The target for a new selection is 200 ms; the test fails above it.

| Step | When | Time |
|---|---|---|
| Call tree | Once for each setting of "hide system code" and "inlined" | 82 ms |
| All numbers for a selection | Each new selection | 6 to 17 ms |
| Callers and callees of a function | Each function picked | 0.6 ms |
| Threads over time, 1,000 parts | Once for each width | 11 ms |

## Against other editors

`tools/bench/editors/editor_bench.py` measures codetools, VS Code and Visual Studio the same way on one computer: real keys, timed until the
pixels change. Added 2026-12-26; results: [large-files.md](large-files.md#where-it-stands-against-the-others). A run that was stopped goes on
with `--out <its folder>`.

```
pip install pillow psutil
python tools/bench/editors/editor_bench.py prepare vs                      once per computer: answer Visual Studio's first question, then close it
python tools/bench/editors/editor_bench.py open codetools vscode vs        opening and memory; sends no input
python tools/bench/editors/editor_bench.py full codetools vscode vs --sizes 2mb 10mb --rounds 2      takes the mouse and keyboard
python tools/bench/editors/editor_bench.py comment codetools --sizes 10mb      /* typed on line 1 and letters right after it; takes them too
```

- **Files** are generated, the same on every computer (`tiny`, `2mb`, `10mb`, `20mb`, `50mb`). They, the results, a screenshot per run and
  `table.md` (ready to paste) are in `out/editor-bench/`, not in git. `about.json` has the computer, the date and the versions.
- **Editors** run on settings of their own: VS Code with an empty profile and no extensions, Visual Studio with `/rootsuffix EditorBench`, codetools with
  empty settings. `CT_EXE`, `CODE_EXE` and `VS_EXE` choose other programs, `CT_SETTINGS` what codetools' settings file says
  (`{ editor: { largeFileColorsMB: 200 } }`). codetools is `ninja-release`: build it first.
- **It waits until other programs use less than two cores**, for up to 15 minutes, and marks a run `BUSY` if they used more than that while it opened. A build
  running next to it doubled our opening times in the first trial. Look at the screenshots too: they show what was on the screen.
- Text shown is when at least 85% of the final picture of the code is there. Settled is when the editor has used under 20% of a core for 2 s. Memory is
  the private bytes of the editor and every process it started; Visual Studio can use a service another window started, which is not counted.

## What each number is

### Lexing / highlighting (`lex`)

Today the editor's highlight pass (HighlightController + `analyzeCpp`) waits 50 ms after typing, then on a worker builds
a **new** `lex::SyntaxHighlighter` over the whole document and takes every line's spans. `lex::SyntaxHighlighter` is
already incremental (edit it with `replace()`; `spans()` re-lexes only dirty lines and stops when a line's exit state
matches), but the editor doesn't keep one.

| Field | Meaning |
|---|---|
| `throughputMBps`, `fullPassMs` | One whole-document pass, as the editor runs it (best of three), over up to 2000 files spread over the tree plus the 20 largest |
| `slowestFiles` | The ten slowest files |
| `incremental[].wholeDocumentPassMs` | The current cost per pass, for the five largest files |
| `incremental[].keptHighlighterKeystrokeMs` | One character typed in the middle of the file, then the 60-line viewport's spans, with one highlighter kept |
| `incremental[].openRawStringAtTop*` | The worst edit: `R"bench(` typed on line 1 and never closed, so the rest of the file becomes a string. Viewport only, then the rest of the file, then taking it out again |

Not timed: folds (`cppFoldsFor`) and turning spans into newui style ranges, which the editor's pass also does.

### libclang (`clang`)

Per translation unit (spread over the compile database), with the flags the IDE would use (`compileFlagsFor`):

| Field | Meaning |
|---|---|
| `flagsLookupMs` | `compileFlagsFor()` |
| `firstParseMs` | `cpptools::Session::update()`, first time: builds the preamble |
| `reparseMs` | Median of five reparses after an edit below the includes (preamble reused): what diagnostics cost while typing |
| `includeEditReparseMs` | A reparse after adding an `#include` at the top: the preamble is rebuilt |
| `completion` | `clang_codeCompleteAt` just inside the largest function's body (everything in scope, the expensive case), with the Session's parse options: first request, then the median of three more, and the result count. `afterEditMs`: a line typed just before the point, then a request with no reparse first (libclang reparses inside the request) |
| `completionWithCache` | The same with `CXTranslationUnit_CacheCompletionResults` added, plus what that does to parse and reparse times |
| `completionUnit` | What the editor does: a `cpptools::CompletionSession` (the cache, and our own conversion of the results): `parseMs` (with the reparse that fills the cache), the first request, the median request after each of five edits with no refresh, and the idle refresh |
| `completionUnitMemory` | The process before and after one completion unit, then a second, before anything else is parsed |
| `completionPoint` | `function body`, or `end of file` when no function body was found (macro-heavy code such as gtest's `TEST()` or asmjit hides them) |
| `mainFileErrors` | Errors in the file itself: above 0 usually means wrong or incomplete flags, and the file's numbers are suspect |

### Project index (`index`)

| Field | Meaning |
|---|---|
| `coldMs`, `coldFilesPerSecond` | `ProjectIndex::indexFiles()` from nothing, on `--threads` workers |
| `memoryAfterCold` | The process after indexing (working set, peak, private) |
| `cacheMB`, `saveMs`, `loadMs` | The cache file, and saving and loading it |
| `warmMs` | Indexing the same files again after a load: all up to date, nothing parsed |
| `findSymbolsMs`, `referencesToBusiestClassMs` | Symbol search (feature 24) and find references (feature 21) |

### Editor (`gui`)

Each file gets its own IDE on a temp copy of it (with the project's flags as `compile_flags.txt`). A small file runs
first as the control. Every step is timed from the input to the IDE being idle again (its UI queue empty).

| Field | Meaning |
|---|---|
| `idleRoundTripMs` | The driver's own overhead: an idle request with nothing to do |
| `launchToIdleMs`, `explorerReadyMs`, `openToIdleMs` | Start the IDE; the explorer listing the folder; open the file from the explorer (until the editor shows its text and the IDE is idle) |
| `keystrokeMs`, `enterMs`, `backspaceMs`, `pageDownMs` | Per key; `netMedian`/`netP95` subtract the idle round trip's median |
| `ctrlEndMs`, `ctrlHomeMs` | Jumps to the end and back |
| `letterTopMs`, `enterTopMs`, `letterEndMs`, `enterEndMs` | Per key at the top and the end of the file, `--key-gap-ms` apart (time for a highlight pass to land) |
| `fastTopBehindMs`, `fastEndBehindMs` | 40 keys, 33 ms apart: how long after the last key the IDE is idle again |
| `processAfterOpen`, `processAtEnd` | The IDE's memory, handles, USER and GDI objects, after background work settled |

The driver brings the window forward and uses SendInput for every key, so absolute times are upper bounds. The
**difference between the large file and the control** is what the file's size costs. Not measured: how long after a
keystroke the libclang squiggles update (that work is on a worker, after the UI is idle).

## Proposed targets

Proposals, to be adjusted once real numbers are in.

| Measure | Target | If missed |
|---|---|---|
| Keystroke, large file, net | median ≤ 8 ms, p95 ≤ 16 ms (one frame at 60 Hz), and close to the control | Profile the UI thread's per-edit work (style range shifting, layout) |
| Page down, net | p95 ≤ 16 ms | Paint and layout of the text control |
| Whole-document lex pass, largest files | ≤ 10 ms | Do CCE-11: keep one `SyntaxHighlighter` per document and feed it the edits |
| Reparse while typing | median ≤ 200 ms, p95 ≤ 500 ms | Look at what the preamble misses; time the session's worker queue |
| Completion (`completionUnit`, after an edit) | median ≤ 100 ms, p95 ≤ 300 ms | Compare with `completionWithCache` (libclang alone): the rest is our conversion of the results |
| Open a large file to idle | ≤ 500 ms | |
| Index | Report files/s and MB per 1000 translation units | The two-tier index (feature 8) |

## Baseline (2026-12-21/22)

**Machine:** Lenovo 21M5001CGQ laptop, AMD Ryzen 7 7735HS (8 cores, 16 threads, boost to about 4.75 GHz), 63 GB RAM,
WD Green SN3000 NVMe SSD, Windows 11 Pro 23H2 (22631), on AC, Balanced power plan. `C:\code` excluded from Defender.
LLVM 23.1.2 from source (Release, `/MD`). cpp_codetools at `b258072` plus the benchmark patch, `laptop-ninja-release`.
**Corpus:** this repo, 832 translation units in the compile database (newui and its third-party code included).

| Measure | Result | Target | |
|---|---|---|---|
| Keystroke, page down, Enter, Backspace: large file (4,153 lines) vs the control | The same as the control, within one frame | net ≤ 8 / 16 ms, close to the control | ✓ |
| Whole-document lex pass (2,001 files) | median 0.16 ms, p95 1.7 ms; largest own file (5,534 lines) 9.2 ms; worst 29–46 ms (asmjit's 18,074-line test) | ≤ 10 ms | ✓ for real code |
| Kept highlighter, per keystroke (five largest files) | 0.04–0.13 ms; exactly one line re-lexed per keystroke | | ✓ |
| Reparse while typing (20 files) | median 122 ms, p95 536 ms | ≤ 200 / 500 ms | ✓ / just over |
| First parse (time to first squiggles) | median 2.5 s, p95 7.6 s (files including Clang's AST headers) | | |
| Edit to an `#include` (preamble rebuilt) | median 2.4 s | | |
| **Completion**, Session options | median **461 ms**, p95 **747 ms** | ≤ 100 / 300 ms | ✗ |
| Completion with `CacheCompletionResults` | median 47 ms, p95 252 ms; but reparse median 528 ms, p95 1,148 ms (×4.3) | | ✓ completion, ✗ reparse |
| **Open a 4,153-line file** to idle | **1,082 ms** (20-line control: 110 ms) | ≤ 500 ms | ✗ |
| Index, cold (832 files, 15 workers) | 645 s, 1.3 files/s, 0 failed; working set 686 MB after, 3.5 GB peak | | slow per file (since improved: "Index without header bodies") |
| Index cache | 110 MB; save 0.7 s, load 1.6 s; warm check 99 ms | | ✓ |
| Index queries | find references 1 ms, symbol search 44 ms, all classes (5,486) 48 ms | | ✓ |
| libclang memory | peak 502 MB per process (one TU at a time) | | |

**Index thread sweep** (the same 100 files, cold):

| Threads | Time | Files/s | vs the row above | Peak memory |
|---|---|---|---|---|
| 4 | 122.6 s | 0.82 | | 0.9 GB |
| 8 | 64.5 s | 1.55 | ×1.90 (ideal ×2.0) | 1.4 GB |
| 15 | 46.1 s | 2.17 | ×1.40 (hyperthreading on 8 cores) | 2.1 GB |

**What the baseline says:**
- **Lexing is not a problem; CCE-11 stays parked.** The whole-document pass exceeds 10 ms only on 6,000+-line files,
  mostly generated or vendored, and it runs on a worker after a 50 ms pause: it delays colours, never typing.
- **Typing and scrolling don't depend on file size**, below this benchmark's resolution (the driver's idle answer comes
  once a frame, about 16 ms). Sub-frame numbers need the IDE to time its own edit and paint work.
- **Completion needs `CacheCompletionResults`, but not on the diagnostics session** (built, see "Completion unit" below)**:** it makes completion about 10×
  faster and every reparse about 4× slower. Feature 22 uses a separate completion translation unit (see the roadmap).
  The second run (below) shows the cached completion costs the same right after an edit, so that unit needs no
  reparse before each request.
- **Opening a large file costs about 1 s on the UI side** (libclang's parse is in the background): something done over
  the whole file at open. Profile opening `DesignerView.cpp` in `codetools.exe`.
- **The index scales well across workers; each file is the cost:** about 5 s per file on one worker, twice the
  editor's first parse, because the index compiles every inline function body in every header (it parses with
  `CXTranslationUnit_KeepGoing` only; changed 2027-01-02, see "Index without header bodies"). The full run's 1.3 files/s against the sweep's 2.2 is sustained-load clock
  throttling plus a heavier file mix. See feature 8 in the roadmap. Memory is about 140–220 MB per worker at peak.
- **Completion was skipped on 3 of 20 files** with no visible function body (`a64assembler.cpp`, `virtmem.cpp`,
  `test_dialogs.cpp`); the benchmark now completes at the end of the file there (`completionPoint`).

**Second libclang run (2026-12-22, same 20 files, with the after-edit case and the fallback):**

| Measure | Median | p95 |
|---|---|---|
| Completion, Session options | 482 ms | 808 ms |
| Completion right after an edit, no reparse | 479 ms | 774 ms |
| Completion with `CacheCompletionResults` | 48 ms | 251 ms |
| **The same, right after an edit, no reparse** | **46 ms** | **250 ms** |
| Reparse with the cache (vs 127 ms without) | 548 ms | 1,183 ms |

- **An edit doesn't cost the cache anything.** Typing a line at the completion point and asking again, with no
  reparse, costs the same as asking without the edit (46 vs 48 ms median), on every file. The completion translation
  unit (feature 22) can answer straight after each keystroke and refresh only when idle.
- **All 20 files now complete**, the 3 at the end of the file. The medians are slightly higher than the first run's
  because those 3 are included.
- **One outlier:** `src/analysis/templateanalysis.cpp` takes 250 ms with the cache (461 ms without), the only file the
  cache helps by less than 5×; it alone sets the p95. Its first parse is also the slowest (7.5 s, Clang's AST headers).
  Look at where its time goes before tuning feature 22 further.
- First parse, reparse and memory match the first run (first parse median 2.6 s, reparse 127 ms, 503 MB peak).

## Completion unit (2026-12-24, feature 22)

**Another machine than the baseline:** desktop, AMD Ryzen 9 7900X (12 cores), 63 GB RAM, Windows 11 Pro, LLVM 23.1.2,
cpp_codetools at `dbc87c1` plus feature 22, newui `d6f00e1` plus the `JSON5_CLASS` change below; 20 of 979 translation units (the `ninja-debug` compile
database, a Release benchmark). Compare within this table, not with the laptop's numbers above.

| Measure | Median | p95 | Target | |
|---|---|---|---|---|
| Session options, no cache (libclang alone), after an edit | 229 ms | 291 ms | | |
| With the cache (libclang alone), after an edit | 22 ms | 46 ms | | |
| **`CompletionSession`: first request** | **54 ms** | 88 ms | | |
| **`CompletionSession`: after an edit, no refresh** | **52 ms** | **91 ms** | ≤ 100 / 300 ms | ✓ |
| `CompletionSession`: idle refresh | 59 ms | 267 ms | | |

- **`JSON5_CLASS` made one file slow (fixed).** The first run's p95 was 438 ms, all of it `ide/Workspace.cpp` (now 61 ms).
  The macro defined ordinary functions with an `auto` return type, so Clang instantiated their `std::tuple`s of references
  as soon as it read each of the file's 10 `JSON5_CLASS` lines, on every completion and every reparse. In newui's
  `json5_base.hpp` they are now one member template, instantiated only when used. The same applies to any `auto` function
  with heavy templates in a `.cpp` file; in the includes at the top it costs nothing (the preamble).
- **`templateanalysis.cpp`**, the outlier of the second run above, is another case: 72 ms here (libclang alone), about
  45 ms of it for Clang's `RecursiveASTVisitor` base class. Left as it is.
- **libclang fills the completion cache on a reparse only, not on the first parse.** A unit that is parsed once and
  asked completes at the uncached speed (297 ms median here). The runs above didn't show it because they reparse before
  completing. `CompletionSession` reparses once after a parse from scratch, about 0.3 s more on a parse nobody waits for.
- **Our conversion of the results** (up to 67,000 names, macros over half of them) is the other 30 ms.
- **Memory** (working set / private): the first unit (`a64assembler.cpp`, small) +60 / +40 MB, the next
  (`test_shapes.cpp`, newui's headers) +85 / +61 MB. The default of two units per window is affordable.

## Find in Files (2026-12-27, feature 25)

The desktop of the completion runs, a Release build, on fresh clones without build folders. Time from the `search_files` request to
its answer over the MCP pipe (polled every 30 ms, so that is the resolution), while the C++ files were still being indexed.

| Search | cpp_codetools: 1,621 text files read (the clone is 275 MB) | bob: 540 text files read (9 MB) |
|---|---|---|
| Text that isn't there, first time | 159 ms | 63 ms |
| Again | 126 ms | 63 ms |
| `return`, match case: stopped at 10,000 matches | 203 ms | 74 ms |
| Regular expression `\bget[A-Z]\w+\(` | 335 ms (1,728 matches) | 112 ms (1,378) |
| Symbols whose name fits "get" (`workspace_symbols`) | 33-47 ms | 37-47 ms |

**Typing meanwhile** (one key at a time, from the key to the IDE being idle; the C++ files still being indexed):

| | cpp_codetools: median / p95 / worst | bob |
|---|---|---|
| No search | 15.9 / 31.2 / 31.6 ms | 15.9 / 30.6 / 32.3 ms |
| While every file is read (a regular expression that finds nothing) | 15.8 / 31.7 / 31.7 ms (14 keys) | 15.9 / 16.0 / 16.0 ms (4 keys) |
| While 10,000 matches stream into the list | 16.1 / 31.6 / 31.6 ms (3 keys) | over before the first key |
| Afterwards, with those 10,000 rows in the list | 15.9 / 16.5 / 32.9 ms | 15.9 / 16.5 / 16.5 ms |

No stall showed. The driver measures in steps of about 16 ms, so smaller differences are not visible, and the searches end so
soon that few keys fall inside one: this rules out a stall, it isn't a precise figure.

The clones had just been written, so Windows still had most of them in memory: a first search after a restart takes longer (not
measured). Not compared with other editors yet. To repeat, with `CODETOOLS_SEARCH_FOLDER` set to a copy nobody needs:

```
codetools_guitests --gtest_also_run_disabled_tests --gtest_filter=GoToMcp.DISABLED_TimesSearchingABigFolder
codetools_guitests --gtest_also_run_disabled_tests --gtest_filter=FindInFilesGui.DISABLED_TimesTypingWhileABigFolderIsSearched
```

The second takes the keyboard.

## Format Document (2026-12-28, feature 27)

The desktop of the runs above, a Release build. `CppEditor.cpp` repeated up to each size and formatted as LLVM, a style it isn't written
in, so nearly every line changes. Time from the `format_document` request to its answer over the MCP pipe, one run each; "window busy" is
the longest the UI thread took to answer the test meanwhile.

| File | Total | Places changed | Window busy at most |
|---|---|---|---|
| 100 KB | 78 ms | 3,146 | 16 ms |
| 1 MB | 706 ms | 32,754 | 64 ms |
| 10 MB | 8.6 s | 327,370 | 407 ms |

Over MCP the formatting is always off the UI thread. Shift+Alt+F does it there up to 200K characters
(since 2026-12-28; 1M before, which held the window for about 0.7 s): on `CppEditor.cpp` cut to size, 69-73 ms for 100K characters and
128-135 ms for 200K, three runs each, applying the edits included. Not compared with other editors yet. To repeat:

```
set CODETOOLS_FORMAT_SOURCE=<a C++ file>
codetools_guitests --gtest_also_run_disabled_tests --gtest_filter=FormatMcp.DISABLED_TimesFormattingBigFiles
```

**libclang with `-fspell-checking`** ("did you mean"), `CppEditor.cpp`, median reparse of 7, two rounds: unchanged file 219 / 205 ms with,
231 / 205 ms without; with 20 lines of misspelled names 282 / 272 ms with, 304 / 284 ms without. No measurable cost.

## Names by meaning (2026-12-28, feature 26)

The desktop of the runs above, Release builds, libclang 23.1.2. All of this is on a worker but for "applied".

**In the editor's own pass** (parse, names, preprocessor, problems), four runs each:

| File | Reparse alone | The screen's names known, after the pass began | Whole pass with names | Without | Names | Applied to the text (UI thread), all together |
|---|---|---|---|---|---|---|
| `DesignerView.cpp`, 4,214 lines, 0.2 MB | 323-333 ms | 334-339 ms | 645-653 ms | 627-639 ms | 9,581 | 0.14-0.23 ms |
| `CppEditor.cpp`, 2,308 lines | 203-209 ms | 209-226 ms | 509-531 ms | 499-512 ms | 5,234 | 0.06-0.16 ms |
| `big_2mb.cpp`, 108,720 lines | 509-512 ms | 511-514 ms | 606-610 ms | 542-545 ms | 78,564 | 0.51-0.59 ms (33 stretches, each at most 0.14 ms) |

So the names add 6 to 29 ms to the pass on the 0.1 and 0.2 MB files and about 65 ms on the 2 MB one, and the screen's are there within about 15 ms of the
parse. Applying costs nothing worth counting; repainting the lines on the screen is not in it. To repeat:

```
nativeeditcontrols_tests --gtest_also_run_disabled_tests --gtest_filter=CppEditorMeanings.DISABLED_Timings --meanings-file=<a C++ file> --meanings-build=<the folder of a compile_commands.json>
nativeeditcontrols_tests --gtest_also_run_disabled_tests --gtest_filter=CodeFormat.DISABLED_TimesFormattingInline --format-file=<a C++ file>
```

**Typing with the colors on screen**, `editor_bench.py full` on its 2 MB file (fields and parameters on every screen), the same program with
`editor.semanticHighlighting` on and off in turns, one session at 144 Hz (a frame is 7 ms), two runs each, median (slowest) ms:

| | On | Off |
|---|---|---|
| One letter, top | 14 (15) / 14 (15) | 11 (15) / 13 (15) |
| One letter, end | 14 (15) / 13 (15) | 12 (15) / 12 (16) |
| Enter, top | 15 (28) / 16 (22) | 17 (29) / 15 (22) |
| 40 letters 33 ms apart, top: final after the last | 24 / 24 | 23 / 22 |
| The same at the end | 24 / 41 | 23 / 16 |
| Page Down | 15 (15) / 15 (15) | 15 (17) / 14 (17) |
| Mouse wheel | 14 (16) / 14 (17) | 10 (15) / 11 (15) |
| Settled after opening | 2.4 / 2.3 s | 2.6 / 2.3 s |
| Memory | 402 / 409 MB | 402 / 401 MB |

A letter stays at the 14 ms of [large-files.md](large-files.md#where-it-stands-against-the-others). The names may cost 1 to 2 ms a letter and 3 to 4 ms a wheel step, always
less than a frame; two runs can't say it closer, nor whether the one 41 is more than chance. 10 MB is over the limit for names: 14 ms a
letter with the option on, 12 and 14 off (the second "on" run there was interrupted by other mouse or keyboard input and isn't counted).

**A cursor walk against `clang_tokenize` + `clang_annotateTokens`**, by a throwaway program on a parsed unit:

| File | annotateTokens: whole file / 60 lines | Walk: whole file / 60 lines |
|---|---|---|
| `CppEditor.cpp` | 3.5-4.2 / 0.3 ms | 1.6-2.1 ms (the first after a parse 10-16) / 0.5-0.8 ms |
| `test_code_format.cpp` (GoogleTest) | 5.4 ms, 367 of 891 names unknown | 2.0 ms, 64 unknown |
| `big_2mb.cpp` | 65-80 / 0.2 ms | 23 / 0.6 ms |

The walk is what the editor uses. With a detailed preprocessing record it visits 135,000 cursors instead of 16,000, so macros come from the
preprocessor pass that already runs instead.

## git status (2026-12-28, feature 35)

git 2.49.0 for Windows, the status command as the IDE runs it (untracked and ignored files too), started from a script on the desktop
of the runs above; files already in the disk cache.

| Repository | Tracked files | Output | Time |
|---|---|---|---|
| cpp_codetools | 2,415 | 393 KB (build folders, ignored) | 75-78 ms |
| bob | 777 | | 18 ms |
| newui | 2,781 | | 20 ms |
| LLVM 19.1.6 | 145,895 | 24 MB (its build folders, untracked) | 343-423 ms |
| LLVM, tracked files only | 145,895 | | 278-295 ms |

LLVM is an unpacked source archive, indexed for this into a scratch git folder, not a clone; fsmonitor and the untracked cache are off,
as in the IDE. The time to read the answer and update the explorer isn't in it. A read starts about 300 ms after a
change, one at a time.

## Pairing lines in a diff (2026-12-29, feature 35)

`git::align` on both versions of every source and text file changed by the last 120 commits of bob, cpp_codetools and newui (4,603 pairs),
Release options, a scratch program. It includes the exact line diff it starts from.

| | |
|---|---|
| Median | 0.24 ms |
| 95th percentile | 2.5 ms |
| Longest (DesignerEditor.cpp, 3,292 lines in both versions together) | 18.7 ms, 14.3 of it the exact diff |

Each pair's changes, applied one by one, gave the new version. Lexing for the colors, and drawing, aren't in it. Finding the methods for the
headings (`ide/git/Declarations`) took 0.11 ms a file on average over 1,245 C++ files, 3.0 ms at most.

## Reading a repository's history

2026-12-29, Release, a made-up repository with 50,000 commits, 20 branches and a merge every 25 commits.

| | |
|---|---|
| The History tab opened, to its first rows | 0.53 s |
| Reading and ordering the commits | 0.59 s (git's own part 0.24 s) |
| Laying out the graph, folded / every commit (50,000 rows) | 4 ms / 17 ms |
| A letter typed in "Find a commit", with every commit shown | 8 to 44 ms |
| The Repository view's read | 0.75 s |

It was 35 s before `build::Process` got an output pipe of 1 MB: it looks at the pipe every 15 ms, and the default holds 4 KB. Everything that
reads much from a program gained by it.

## Index without header bodies (2027-01-02)

Before and after the index stopped parsing function bodies in headers (feature 8, `detail::IndexSession`).

**Machine:** not the baseline's laptop, so compare only within this section: desktop, AMD Ryzen 9 7900X (12 cores, 24 threads), 63 GB RAM,
Windows 11 Pro 26100. Release, no build running, before and after run in turn.

**Thread sweep** (`--phase index --index-limit 100`: the same 100 of 1,187 files, cold):

| Threads | Before | After | Time saved | Files/s after | Peak before | Peak after |
|---|---|---|---|---|---|---|
| 4 | 30.9 s | 21.4 s | 31% | 4.67 | 789 MB | 560 MB |
| 8 | 18.0 s | 12.0 s | 33% | 8.34 | 1,272 MB | 773 MB |
| 12 | 14.0 s | 9.3 s | 34% | 10.75 | 1,505 MB | 1,051 MB |
| 15 | 13.1 s | 9.3 s | 29% | 10.72 | 1,697 MB | 1,275 MB |
| 23 (the default here) | 13.5 s | 8.6 s | 36% | 11.60 | 2,285 MB | 1,783 MB |

**This repo with 3rdparty and every project header** (1,673 files, 12 workers): 141 s and 2.4 GB peak. Before: 200 s and 259 s in two runs, 3.5 GB.

**What the index holds** was compared file by file (107,527 symbols, 1.41 million references). Nothing is lost. New: references and definitions
inside templates nothing in the file uses, which Clang didn't read before (delayed template parsing), mostly in headers.

**The other ways tried** (100 files with 3rdparty, 12 workers, processor time per file; 1.7 to 1.8 s before):

| | Per file | Why not |
|---|---|---|
| Skip bodies in a preamble, as the editor does | 1.5 to 1.6 s | Building the preamble costs about 0.8 s a file, and the index parses each file once; some includes are recorded for another file or line |
| Clang's C++ API (`shouldSkipFunctionBody`) | 1.0 s | Hardly faster than the 1.1 s of what was built, and the index's extraction would have to be rewritten on the AST |

LLVM was not measured: there was no `compile_commands.json` for it on this machine.

## Smoke run (not comparable)

Checked 2026-12-21 in a Linux container (2 cores, libclang 18.1.3, g++ -O2) on this repo, to prove the console
benchmark works end to end. These are **not** the numbers to decide with: different OS, compiler, libclang and machine.

- Lexing: 309 files at about 78 MB/s; whole-document pass median 0.06 ms, max 3.2 ms (gtest's 7,800-line files).
  A kept highlighter: about 0.02 ms per keystroke. The unclosed raw string: about 0.1 ms for the viewport, 1.6 ms for
  the rest of a 7,800-line file.
- libclang (6 files): first parse median 302 ms, reparse 46 ms, completion 15 ms (2,000 to 4,000 results), 6 ms with
  the completion cache.
- Index (36 files, 1 worker): 3.1 files/s, 155 MB working set, 2.2 MB cache, load 6 ms.

If the Windows numbers look like these, lexing is far from being a problem: CCE-11 can stay parked, and the
editor-side costs to watch are the libclang reparse and the UI thread's own work.
