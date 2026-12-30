# cpp\_codetools performance baseline: summary

Dec 22, 2026 · @Dude

> A snapshot from December 22. Features it calls missing have since been built, and completion has its own translation unit. See [benchmarks.md](benchmarks.md) to measure again.

## Bottom line

The editor’s core is fast: typing, scrolling and highlighting in a 4,153-line file cost no more than in a 20-line one, and diagnostics refresh in a median 122 ms after an edit. Three numbers miss their targets: code completion (461 ms median, target 100 ms), opening a large file (1,082 ms, target 500 ms) and indexing (about 5 s per file). Each has a measured cause and a planned fix, and two of the three sit in features that aren’t built yet. The foundation holds; the slow parts are fixable.

## What was measured

One Release build of cpp\_codetools, measured on a mid-range laptop on 2026-12-21 and 22, working on its own source tree.

- **Machine:** Lenovo laptop, AMD Ryzen 7 7735HS (8 cores, 16 threads), 63 GB RAM, NVMe SSD, Windows 11 Pro, on AC power, Balanced plan, source folder excluded from Defender.
- **Build:** commit `b258072` plus the benchmark patch, LLVM 23.1.2 built from source.
- **Corpus:** this repo, 832 translation units in the compile database (newui and its third-party code included); 2,001 files for the lexing pass.
- **Four areas:** lexing and highlighting, libclang (first parse, reparse, completion), the project index, and the running editor driven by the GUI test driver (open, type, page down).

## Results against targets

Targets are the proposals in `docs/benchmarks.md`; blank where none was set.

| Measure | Result | Target | Verdict |
| --- | --- | --- | --- |
| Typing, page down, Enter, Backspace in a 4,153-line file | Same as a 20-line file, within one frame (16 ms) | net ≤ 8 ms median, ≤ 16 ms p95 | Meets |
| Whole-document lex pass, 2,001 files | median 0.16 ms, p95 1.7 ms; largest own file 9.2 ms | ≤ 10 ms | Meets for real code |
| Kept highlighter, per keystroke | 0.04–0.13 ms, one line re-lexed |  | Meets |
| Diagnostics reparse after an edit | median 122 ms, p95 536 ms | ≤ 200 / 500 ms | Meets / just over |
| First parse of a file (first squiggles) | median 2.5 s, p95 7.6 s |  | No target |
| Edit to an `#include` | median 2.4 s |  | No target |
| Code completion | median 461 ms, p95 747 ms | ≤ 100 / 300 ms | Misses |
| Completion with the completion cache | median 47 ms, p95 252 ms; reparse 4.3× slower | ≤ 100 / 300 ms | Meets, at a cost |
| Open a 4,153-line file to idle | 1,082 ms (20-line file: 110 ms) | ≤ 500 ms | Misses |
| Index, cold, 832 files, 15 workers | 645 s (1.3 files/s); 686 MB after, 3.5 GB peak |  | Slow per file |
| Index thread scaling | 4 → 8 threads ×1.90; 8 → 15 ×1.40 |  | Good |
| Index cache | 110 MB; load 1.6 s; warm check 99 ms |  | Good |
| Index queries | find references 1 ms; symbol search 44 ms |  | Good |

## What it means, area by area

**Typing and scrolling: solved.** File size doesn’t change keystroke cost, so the editor won’t lag on big files. Lexing runs on a worker after a 50 ms pause, so even the rare slow pass (29–46 ms on an 18,074-line vendored test file) delays colours, never typing. Keeping one highlighter per document (CCE-11) stays parked.

**Diagnostics: good.** The precompiled preamble works: a reparse after an edit takes a median 122 ms, against 2.5 s for the first parse. Squiggles follow typing within a fraction of a second. The slow cases are the first open of a file and an edit to an `#include`, both about 2.5 s, because the preamble is rebuilt.

**Completion: the main risk, with a known fix.** At 461 ms median it would feel sluggish. The completion cache cuts it to 47 ms but makes every diagnostics reparse 4.3× slower, so the plan (feature 22) is a separate completion translation unit that keeps the cache and refreshes when idle. The benchmark’s new `afterEditMs` case checks that completion stays fast right after an edit; on Linux it did.

**Opening large files: a UI-side cost to profile.** 1,082 ms against 110 ms for a small file, while typing in the same file is fast, means some step runs over the whole file once at open (highlight application, folding, layout or editor setup). It’s in the editor, not in Clang.

**Index: scales well, too slow per file.** Adding workers helps almost linearly up to the 8 real cores. Each file costs about 5 s because the index compiles every inline function body in every header. Skipping header bodies (as the diagnostics session already does), and indexing each project header once on its own, should roughly halve it. Once built, the cache and queries are fast: a warm start checks the project in 99 ms.

## How it compares with other tools

Typing and diagnostics already sit with the fast editors and with clangd; completion matches plain Clang-based completion but not the “feels instant” mark; indexing can’t be ranked yet. The other tools’ figures come from published measurements on other machines and code, so they place cpp\_codetools in a range rather than rank it.

| Measure | cpp\_codetools | Other tools (published) | Reading |
| --- | --- | --- | --- |
| Typing latency | No measurable cost from file size; the driver resolves one frame (16 ms) | Windows, average per keystroke: GVim 0.9 ms, IntelliJ zero-latency mode 2.9 ms, Sublime Text 8.2 ms, Eclipse 10.1 ms, NetBeans 11.8 ms, IntelliJ default 24.7 ms (max 83.7 ms) ([Fatin](https://www.gwern.net/docs/www/pavelfatin.com/685fb796a1193f8ab42877e1925c28abc1255bee.html)) | Inside the fast group; a finer rank needs keystroke-to-screen measurement |
| Code completion | median 461 ms; 47 ms with the completion cache | clangd’s preamble is what brings its completion under a second ([clangd Preamble.h](https://git.raptorcs.com/git/bcm5719-llvm/plain/clang-tools-extra/clangd/Preamble.h)); libclang without preamble reuse: 3–5 s ([Stack Overflow](https://dev.library.kiwix.org/content/stackoverflow_en_nopic_2021-08/questions/26989374/faster-code-completion-with-clang)) | On par with Clang-based tools today; the cached path reaches the 0.1 s “instant” limit |
| First parse (first squiggles) | median 2.5 s (files including Clang’s AST headers) | Qt Creator with clangd: about 2 s for a small file, 10 s with its bundled clangd ([QTCREATORBUG-31616](https://bugreports.qt.io/browse/QTCREATORBUG-31616)) | Same range as clangd |
| Project index | 832 files in 645 s on 8 cores; 3.5 GB peak | clangd on Chromium: 2–3 hours on a 48-core, 64 GB machine; about 2.7 GB in memory ([Chromium docs](https://chromium.googlesource.com/chromium/src/+/d4afc97b7/docs/clangd.md)); clangd calls LLVM- and Chromium-sized indexes hours of work and several GB ([clangd index design](https://clangd.llvm.org/design/indexing)) | Not comparable per file without the same code; every Clang-based indexer is slow cold, which is why the warm cache matters |

**Thresholds that matter more than rivals.** Responses under 0.1 s feel instant, and under 1 s keep the user’s train of thought ([Nielsen Norman Group](https://www.nngroup.com/articles/powers-of-10-time-scales-in-ux/)). Typing and the cached completion are under 0.1 s; diagnostics reparse (122 ms) and uncached completion (461 ms) sit between the two; opening a large file (1.1 s) and first parse (2.5 s) are past 1 s.

**No published numbers found** for Visual Studio’s IntelliSense or CLion’s engine on comparable measures; both vendors document indexing time only as “depends on project size”.

A head-to-head run would settle the ranking: clangd (`clangd --check` per file, `clangd-indexer` on the repo) and Visual Studio on the same laptop and the same 832 files.

## Caveats

This is one machine, one corpus and one run of each measure, so treat it as a baseline, not a verdict.

- **Mid-sized code only.** cpp\_codetools is 832 translation units. The LLVM corpus, the stated primary target, hasn’t been run yet; completion and index numbers there will be larger.
- **One frame of resolution in the GUI numbers.** The test driver can’t see below 16 ms, so “same as the small file” means within a frame, not identical.
- **Laptop on the Balanced power plan.** A desktop or the High performance plan would be faster across the board; the ratios (large vs small file, cached vs uncached, thread scaling) are what carry over.
- **Features not built yet.** Completion, go to definition and hover aren’t in the editor; their numbers measure the libclang calls they will use, not the finished feature.

## Next steps

1. Rerun the libclang phase with the new `afterEditMs` case, to confirm cached completion stays fast right after an edit on Windows.
2. Profile opening the 4,153-line file and get it under 500 ms.
3. Change the index to skip header function bodies and index project headers once; rerun the 100-file sweep to check the cost per file roughly halves.
4. Run the same benchmarks on the LLVM corpus (300 translation units for the index).
5. Run clangd and Visual Studio on the same laptop and files, for a direct comparison.
6. Build feature 22 (completion) on a separate completion translation unit, and measure it against the 100 ms target.

## Sources

- [Typing with pleasure](https://www.gwern.net/docs/www/pavelfatin.com/685fb796a1193f8ab42877e1925c28abc1255bee.html), Pavel Fatin: editor typing latency on Windows
- [clangd Preamble.h](https://git.raptorcs.com/git/bcm5719-llvm/plain/clang-tools-extra/clangd/Preamble.h): role of the preamble in completion speed
- [Faster code completion with clang](https://dev.library.kiwix.org/content/stackoverflow_en_nopic_2021-08/questions/26989374/faster-code-completion-with-clang), Stack Overflow
- [QTCREATORBUG-31616](https://bugreports.qt.io/browse/QTCREATORBUG-31616): clangd first highlight time in Qt Creator
- [clangd in Chromium](https://chromium.googlesource.com/chromium/src/+/d4afc97b7/docs/clangd.md): background index time and memory
- [The clangd index](https://clangd.llvm.org/design/indexing): index cost on large projects
- [Powers of 10: time scales in UX](https://www.nngroup.com/articles/powers-of-10-time-scales-in-ux/), Nielsen Norman Group
- `docs/benchmarks.md` in the repo: full results, targets and the thread sweep
