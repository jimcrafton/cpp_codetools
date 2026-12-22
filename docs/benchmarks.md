# Benchmarks

*Added 2026-12-21.* Numbers for the decisions in [feature-roadmap.md](feature-roadmap.md): whether to keep a
highlighter per document (tracker CCE-11), whether code completion (feature 22) is fast enough as the session parses
today, how the project index scales toward LLVM, and whether the editor keeps up with typing in large files.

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
codetools_bench_gui --file <large file> [--small <file>] [--flags <compile_flags.txt>] [--keystrokes N] [--pages N]
                    [--settle-ms N] [--label name] [--out results.json] [--unattended]
```

Run one `--phase` per process when memory matters (the script does): peak memory is per process.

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
| `completion` | `clang_codeCompleteAt` just inside the largest function's body (everything in scope, the expensive case), with the Session's parse options: first request, then the median of three more, and the result count |
| `completionWithCache` | The same with `CXTranslationUnit_CacheCompletionResults` added, plus what that does to parse and reparse times |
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
| `launchToIdleMs`, `openToIdleMs` | Start the IDE; open the file from the explorer |
| `keystrokeMs`, `enterMs`, `backspaceMs`, `pageDownMs` | Per key; `netMedian`/`netP95` subtract the idle round trip's median |
| `ctrlEndMs`, `ctrlHomeMs` | Jumps to the end and back |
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
| Completion | median ≤ 100 ms, p95 ≤ 300 ms | Compare with `completionWithCache`; if it fixes completion at an acceptable reparse cost, add the flag to the session |
| Open a large file to idle | ≤ 500 ms | |
| Index | Report files/s and MB per 1000 translation units | The two-tier index (feature 8) |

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
