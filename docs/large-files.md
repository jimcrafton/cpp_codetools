# Large files: codetools against VS Code and Visual Studio

*First measured 2026-12-24, on the laptop described in [benchmarks.md](benchmarks.md); compared again 2026-12-26 on a desktop.*

**In short (2026-12-26):** codetools opens (50 MB: 2 s) and types in files up to 50 MB, about 3 to 6 ms a key at 10 and 50 MB, and holds a 50 MB file with its colors
in 1.2 GB. After fast typing the picture is final within 0.1 s at every size. On
2026-12-24, when it was compared with the other two, typing got slow from 2 MB up and it froze at 50 MB; "Results" and "What it
says" are from that day. The sections after them say what was fixed, in order, each with its own before and after.

## Where it stands against the others

*2026-12-26, all three on one computer (Ryzen 9 7900X), the same files, window size and tool (`tools/bench/editors/editor_bench.py`, see
[benchmarks.md](benchmarks.md#against-other-editors)).* codetools `7b49f71` with the memory change in newui, VS Code 1.138.0 without extensions, Visual Studio
2026 18.11 with its own settings.

Opening, round 1 / round 2:

| | File | codetools | VS Code | Visual Studio |
|---|---|---|---|---|
| Text on screen, from starting the program | tiny (1,082 lines) | **0.4 / 0.4 s** | 1.4 / 1.3 s | 3.8 / 3.8 s |
| | 2 MB | **0.8 / 0.9 s** | 1.4 / 1.4 s | 4.9 / 4.8 s |
| | 10 MB | 2.6 / 2.5 s | **1.4 / 1.3 s** | 9.5 / 9.3 s |
| | 50 MB | 11.0 / 10.8 s | **1.3 / 1.4 s** | 35.6 / 35.0 s |
| Settled: under 20% of a core for 2 s | tiny | 0.7 / 0.9 s | 4.5 / 4.3 s | 3.7 / 4.4 s |
| | 2 MB | 2.4 / 2.4 s | 8.3 / 8.3 s | 14.8 / 14.3 s |
| | 10 MB | 3.6 / 3.5 s | 4.3 / 4.3 s | 115.9 / 117.0 s |
| | 50 MB | 11.0 / 10.8 s | **4.5 / 4.5 s** | not within 120 s |
| Memory then (private, all processes) | tiny | **0.14 / 0.15 GB** | 1.5 / 1.5 GB | 1.0 / 1.0 GB |
| | 2 MB | **0.42 / 0.42 GB** | 1.6 / 1.6 GB | 1.3 / 1.3 GB |
| | 10 MB | **0.49 / 0.48 GB** | 1.3 / 1.3 GB | 4.1 / 4.1 GB |
| | 50 MB | **1.0 / 1.0 GB** | 1.4 / 1.3 GB | 3.9 / 3.6 GB, still working |

Key press to screen, milliseconds, median (slowest in brackets), 20 presses (10 for Enter, 3 for the jumps):

| | File | codetools | VS Code | Visual Studio |
|---|---|---|---|---|
| Type one letter, top | 2 MB | 14 (14) | 14 (21) | 8 (12) |
| | 10 MB | 14 (19) | 14 (18) | 11 (18) |
| | 50 MB | 14 (28) | 12 (22) | 10 (14) |
| Type one letter, end | 2 MB | 14 (46) | 14 (20) | 7 (16) |
| | 10 MB | 13 (18) | 14 (19) | 7 (39) |
| | 50 MB | 14 (35) | 14 (20) | 7 (15) |
| Enter, top | 2 MB | 14 (15) | 17 (23) | 14 (16) |
| | 10 MB | 15 (21) | 15 (22) | 15 (19) |
| | 50 MB | 15 (48) | 15 (22) | 15 (23) |
| Ctrl+End | 2 / 10 / 50 MB | 14 / 14 / 14 | 21 / 15 / 15 | 30 / 31 / 28 |
| Page Down | 2 / 10 / 50 MB | 14 / 14 / 14 | 15 / 15 / 15 | 28 / 40 / 35 |
| Mouse wheel | 2 / 10 / 50 MB | 10 / 10 / 11 | 21 / 15 / 15 | 14 / 14 / 13 |
| 40 letters 33 ms apart, top: the picture is final after the last one | 2 MB | **177** | 10 | 13 |
| | 10 MB | **606** | 12 | 11 |
| | 50 MB (no colors) | 10 | 17 | 11 |

- **Typing, scrolling and jumping no longer depend on the file's size**, and cost about what they do in the others. On 2026-12-24 a letter took 335 ms at 2 MB (see
  "Results"). Visual Studio shows a letter 3 to 7 ms earlier.
- **Memory is the lowest of the three at every size.**
- **Opening is where we were behind**: eight times slower than VS Code at 50 MB, nearly all of it measuring every line. Changed after this table: text on
  screen in 0.5 s at 2 MB, 0.7 s at 10 MB and 1.95 s at 50 MB, against 1.4 s at every size for VS Code. See "Opening without measuring every line".
- **After fast typing our picture changed for longer**, and that grew with the file: colors arriving from a pass over the whole text. Changed after this table: 44 to 95 ms
  at every size, with colors on at 50 MB too. See "Colors without whole-file work".
- **How often the screen is updated matters.** This computer has a 144 Hz and a 60 Hz monitor, and Windows used either. The table is one
  session, apparently at 144 Hz (7 ms a frame). An earlier one the same evening ran at about 60: everything came out as 17 or 34 ms, a letter 16 to 17 in all three. Compare within
  one session only.
- **Three letter rows of that earlier session got no answer** and were repeated (codetools 10 and 50 MB, VS Code 50 MB). The tool had probably watched the wrong line: a
  picture from a later run shows it watching codetools' Output panel, where a message had appeared. It now checks. All letters were answered then.
- **Open**: in the tiny file in codetools, two Enters at the top got no answer in one round of two, and one Enter at the end took about 240 ms in both.
- **What each one does differs.** VS Code had no extensions, so no analysis, and no colors or folding at 10 and 50 MB (it says so itself). Visual Studio analyzed the C++.
  codetools analyzes up to 8 MB and colored up to 20 MB then, 64 MB now (see "Large-file mode").
- **The others have limits too** (looked up 2026-12-26). VS Code: no coloring above 20 MB or 300,000 lines, and nothing sent to extensions above 50 MB
  (read in the code of 1.138; `editor.largeFileOptimizations`). [CLion](https://www.jetbrains.com/help/clion/configuring-file-size-limit.html.md): no completion or
  highlighting in C and C++ files above 500,000 characters. Notepad++: no highlighting above 200 MB. For Visual Studio no documented limit was found.

## What was measured on 2026-12-24

On a laptop, before the fixes; this and the next two sections are about that day.

Each editor was treated as a black box: real keys and wheel turns through `SendInput`, timed until the pixels of the text
area changed. That is what a person sees, and it works the same for all three. One frame is about 17 ms, so 17 is as
fast as it gets.

- **codetools**: `newui-port-merge` at `2b28686` plus the terminal fixes, newui `port-merge` at `9074fec`, Release.
- **VS Code** 1.131.0: a fresh profile, no extensions, so colouring only and no C++ analysis.
- **Visual Studio** 2026 Community 18.10: its own settings (`/rootsuffix EditorBench`), the file opened on its own, C++ IntelliSense on.
- **Files**: generated C++ (repeated small classes), 2 MB (89,413 lines), 10 MB (444,901) and 50 MB (2,213,253), and a
  tiny one as the control.

## Results

*As of 2026-12-24, before all the fixes.*

Key press to screen, median ms (p95 in brackets):

| | File | codetools | VS Code | Visual Studio |
|---|---|---|---|---|
| Type, top of the file | tiny | 17 (18) | 17 (35) | 16 (18) |
| | 2 MB | **335 (368)** | 17 (51) | 16 (17) |
| | 10 MB | **217 (235)** | 18 (35) | 16 (18) |
| | 50 MB | **484 (568)** | 17 (33) | 16 (32) |
| Type, end of the file | 2 MB | **333 (355)** | 16 (34) | 16 (17) |
| | 10 MB | **217 (236)** | 17 (18) | 16 (19) |
| | 50 MB | **nothing in 15 s** | 16 (33) | 17 (19) |
| Enter | 2 MB | **167 (219)** | 36 (68) | 18 (117) |
| | 10 MB | **218 (1,287)** | 33 (68) | 35 (134) |
| | 50 MB | **nothing in 15 s** | 17 (35) | 35 (218) |
| Mouse wheel | 2 MB | 17 (19) | 33 (52) | 17 (35) |
| | 10 MB | 33 (**5,196**) | 34 (51) | 33 (36) |
| | 50 MB | 52, then **nothing in 15 s** | 35 (51) | 17 (38) |
| Ctrl+End | 2 MB | 16 | 35 | 34 |
| | 10 MB | 34 | 33 | 51 |
| | 50 MB | **nothing in 30 s** | 16 | 52 |
| Page Down | any | **does nothing** | 16-34 | 34-53 |

Opening, from starting the program:

| | File | codetools | VS Code | Visual Studio |
|---|---|---|---|---|
| Text on screen | tiny | 0.6 s | 1.9 s | 5.1 s |
| | 2 MB | 1.1 s | 1.9 s | 5.2 s |
| | 10 MB | 3.6 s | 2.1 s | 10.8 s |
| | 50 MB | 15.9 s | 2.4 s | 34.7 s |
| Background work done | 2 MB | 3.3 s | 11.5 s | 30.1 s |
| | 10 MB | 18.6 s | 7.4 s | not within 90 s |
| | 50 MB | not within 90 s | 5.6 s | not within 90 s |
| Memory after loading (private, all processes) | tiny | 0.2 GB | 1.3 GB | 1.0 GB |
| | 2 MB | 0.6 GB | 1.3 GB | 1.2 GB |
| | 10 MB | 2.2 GB | 1.1 GB | 3.6 GB |
| | 50 MB | 9.1 GB | 1.1 GB | 5.1 GB |

## What it says

*Also as of 2026-12-24.*

- **The cost of an edit grows with the file.** On the tiny file codetools is as fast as the others.
- **Visual Studio is the fairer comparison**: it also analyses the C++, is slow to load and uses a lot of memory, but its
  typing never waits for that work.
- **VS Code probably stays fast by doing less.** It has large-file limits that turn off colouring and other features. We
  have none: every pass runs on a file of any size.

## Limits of these numbers

- One run per editor and size. The 2 MB typing figure came out the same (335 ms) in an earlier trial run.
- 2 MB is slower than 10 MB because its highlight passes finish between two keys, so nearly every key waits for one to be
  applied (see "Where the time went").
- Fast typing was not compared between the three editors: in that run the tool misread it when the editor froze. It was
  fixed for the comparison below.
- Memory adds up each process's private bytes.

## The newui port did not cause it

The same code (`14b456f`) with newui from before the port (`ab912bf`), against `538a563` with newui `9074fec`, in turns,
two rounds. Milliseconds, round 1 / round 2:

| | File | Before the port | After |
|---|---|---|---|
| Type one letter, median | tiny | 17 / 17 | 16 / 16 |
| | 2 MB | 384 / 367 | 368 / 335 |
| | 10 MB | 233 / 217 | 217 / 201 |
| Fast typing (40 keys, 33 ms apart): the screen catches up after the last key | tiny | 46 / 66 | 47 / 47 |
| | 2 MB | 566 / 532 | 531 / 530 |
| | 10 MB | 2,271 / 2,153 | 2,116 / 2,085 |
| Enter, median | 2 MB | 183 / 167 | 184 / 168 |
| | 10 MB | 235 / 234 | 234 / 218 |
| Text on screen after launch | 2 MB | 1,167 / 1,155 | 1,152 / 1,147 |
| | 10 MB | 3,690 / 3,616 | 3,569 / 3,500 |

Memory is the same too (0.6 and 2.2 GB). The port added `newui::toWideString(...text())` copies of the whole document in
many places; they make no measurable difference here, so they are not the main cost. 50 MB was not compared.

## Where the time went

Timers and stack samples of the UI thread while typing. The typing itself was not the main cost: a highlight pass landing
(`HighlightController::applyColors`) was, and two things in it.

| Median | 2 MB | 10 MB |
|---|---|---|
| Keeping folds collapsed: each new fold searched all the current ones (16,764 and 83,418 folds) | 340 ms | about 5.5 s (estimated) |
| The layout rebuilt in full, because the pass changed the font runs | 412 ms | 1.1 to 1.7 s |

About 80% of the rebuild was `PieceTree::findLineBreak`, which scanned its piece from the start again for every line.

**Fixed:** `keepCollapsed` looks the folds up in a sorted list (under 1 ms), and `findLineBreak` looks ahead from where it
is first. `0ed9f3e` with newui `9074fec`, without and with the two fixes, in turns; milliseconds, round 1 / round 2:

| | File | Without | With |
|---|---|---|---|
| Type one letter, top, median | 2 MB | 468 / 468 | **100 / 86** |
| | 10 MB | 267 / 251 | 268 / 267 |
| Enter, median | 2 MB | 235 / 234 | **48 / 51** |
| | 10 MB | 315 / 283 | 266 / 253 |
| Enter, slowest | 10 MB | 3,704 / 2,308 | **370 / 332** |
| Mouse wheel, slowest step | 10 MB | 5,796 / 5,746 | **65 / 52** |
| Ctrl+Home | 10 MB | 3,659 / 3,540 | **36 / 33** |
| Fast typing, top: the screen catches up | 2 MB | 736 / 682 | **298 / 298** |
| | 10 MB | 2,367 / 2,374 | 3,354 / 3,286 (see below) |
| Fast typing, end | 10 MB | 1,369 / 1,322 | 2,388 / 2,368 (see below) |

The machine was slower that day than for the tables above, so compare only within this one. Fast typing at 10 MB did not
get slower, though it looks so: with timers in, the 40 keys took 3.3 s to handle either way. The tool waits for the screen to
stay the same for 3 s. With the fixes the new colours arrive inside that time and are counted; without them the editor froze
for 5.5 s first, and the tool stopped waiting. With the fixes, 50 MB (one run) no longer stops answering for good, but is still not usable: 533 ms a
key, the slowest Enter 14 s, Ctrl+Home 7 s.

### Less work per key

At 10 MB every key still cost more than the 33 ms between two keys when typing fast. Three things went:

- `CompletionController::inCommentOrString` moved all 1.4 million colour ranges along with the edit to look at one offset.
  It now asks newui's new `TextControl::styleRangesAt`. Edits typed in a row are also logged as one.
- `TextLayoutEngine::update` (Windows) took the edited line out of the list and put it back, moving all the lines after it
  twice. It now writes over it.
- `ProjectExplorer::selectAtCaret` normalized the path of every symbol each time typing paused. It now checks the lines
  first, and each path once.

`44a555b` with the two fixes above, without and with these three, in turns; milliseconds, round 1 / round 2:

| | File | Without | With |
|---|---|---|---|
| Type one letter, top, median | 2 MB | 51 / 50 | **34 / 34** |
| | 10 MB | 234 / 233 | **67 / 68** |
| Enter, median | 2 MB | 34 / 34 | 34 / 34 |
| | 10 MB | 252 / 251 | **83 / 85** |
| Fast typing, top: the screen catches up | 2 MB | 247 / 231 | 214 / 197 |
| | 10 MB | 3,053 / 3,133 | **1,050 / 1,046** |

The 2 MB "without" figures are lower than the "with" ones in the table before: the machine was faster this time.

### Font runs change without a full layout

*2026-12-25.* When a highlight pass changed only the font runs, `TextLayoutEngine::update` built every line again. It now
compares the old and new runs once and lays out just the lines whose runs differ. An edit does the same for runs outside
the edited lines. A change of folds, inlays, format or size still does the full layout, and so do runs changing on more
than half the lines. Linux and macOS had the same path, and one that laid out every line after the edit; they got the same fix.

In the default colours only comments change the font (italic). So a pass takes this path when a comment changed: typing
in a comment does it, typing code does not.

**Layouts**, from a timer in `update` during one run per row, typing at the end of a comment (220 edits each):

| | File | Before | After |
|---|---|---|---|
| Full layouts per key | both | 0 | 0 |
| Full layouts per pass that lands and changes the font | both | 1 | **0** |
| Such a pass while typing, median | 2 MB (42 passes) | 33 ms | **0.8 ms** |
| | 10 MB (4 passes) | 174 ms | **3.9 ms** |
| First pass after opening (6% of the lines change) | 2 MB | 579 ms | **111 ms** |
| | 10 MB | 2,812 ms | **551 ms** |
| A key whose edit moves font runs, median | 2 MB | 2.4 ms | 1.9 ms |
| | 10 MB | 14.5 ms | **9.7 ms** |
| A key with no font runs after it, median | 2 MB | 1.6 ms | 1.1 ms |
| | 10 MB | 9.8 ms | **4.6 ms** |

**In the IDE**, `codetools_bench_gui`, newui `14cb478` without and with the change, in turns, letters and Enter 250 ms
apart. Milliseconds from the key to the app being idle, round 1 / round 2:

| Typing in a comment | File | Without | With |
|---|---|---|---|
| Type one letter, top, median | 2 MB | 10 / 9 | 10 / 9 |
| | 10 MB | 46 / 44 | 41 / 40 |
| Enter, top, median | 2 MB | 19 / 9 | 10 / 9 |
| | 10 MB | 52 / 52 | 44 / 43 |
| Type one letter, end, median | 2 MB | 16 / 10 | 15 / 9 |
| | 10 MB | 66 / 66 | 58 / 57 |
| Enter, end, median | 2 MB | 14 / 8 | 9 / 7 |
| | 10 MB | 41 / 40 | 31 / 35 |
| Fast typing, top: idle after the last key | 2 MB | 2,932 (see below) / 60 | 67 / 66 |
| | 10 MB | 244 / 226 | **94 / 99** |
| Fast typing, end | 2 MB | 257 (see below) / 64 | 67 / 71 |
| | 10 MB | 152 / 100 | 67 / 88 |

| Typing code | File | Without | With |
|---|---|---|---|
| Type one letter, top, median | 2 MB | 9 / 9 | 9 / 9 |
| | 10 MB | 45 / 44 | 39 / 40 |
| Enter, top, median | 2 MB | 9 / 9 | 8 / 8 |
| | 10 MB | 49 / 46 | 39 / 41 |
| Type one letter, end, median | 2 MB | 14 / 14 | 12 / 12 |
| | 10 MB | 65 / 66 | 61 / 58 |
| Enter, end, median | 2 MB | 8 / 9 | 6 / 6 |
| | 10 MB | 41 / 37 | 33 / 31 |
| Fast typing, top: idle after the last key | 2 MB | 58 / 63 | 59 / 60 |
| | 10 MB | 239 / 240 | **72 / 93** |
| Fast typing, end | 2 MB | 55 / 61 | 61 / 58 |
| | 10 MB | 77 / 98 | 65 / 70 |

- **At 10 MB fast typing at the top falls less than half as far behind.** Code gains as much as comments, so this comes from
  the cheaper keys, not from the passes.
- **At 2 MB the time per key does not change.** A pass lands between two keys, so its 33 ms shows in the first table but
  not here.
- The 2,932 and 257 ms are from the first run of the day, which was slower in most steps. Round 2 and the timer run (64
  and 65 ms) did not repeat it. The cause is not known; do not count it as a gain.
- Do not compare these with the tables above: another computer, other generated files (108,722 and 538,490 lines), and
  timed to the app being idle instead of to the pixels changing.

### Work per key that does not grow with the file

*2026-12-25, after the font run change.* Known costs that grew with the file are gone from a typed letter:

- **Layout:** `TextLayoutEngine` keeps its lines in blocks (`src/linelist.h`). A line's place comes from its block when it is
  read, so an edit no longer moves every line after it, and the widest line is no longer searched for in all of them.
- **Colour, overlay and font runs, and decorations** (`EditedRuns`, `include/newui/editedruns.h`): an edit is written down, and
  only the runs being read are moved. All of them are moved once per 64 edits in different places. Drawing asks for the
  visible ones.
- **The text:** Enter, `}`, the completion list, signature help and the status bar copied the whole text to look at a few
  characters. They read a snapshot now. So do the editing keys and the check for an empty field when painting.

One typed letter in `CppEditor` in a test, Release, median of 60, without the rest of the IDE. "Before" is one run with the
stack sampler on, "after" is two runs without it:

| | File | Before | After |
|---|---|---|---|
| Top | 2 MB | not measured | 2.1 / 2.2 ms |
| | 10 MB | 40 ms | **3.3 / 3.5 ms** |
| End | 2 MB | not measured | 2.2 / 2.2 ms |
| | 10 MB | 32 ms | **3.7 / 3.6 ms** |

**In the IDE**, `codetools_bench_gui`, newui `c736917` with cpp_codetools `b793502`, without and with this change, in turns,
typing in a comment, letters and Enter 250 ms apart. Milliseconds from the key to the app being idle, round 1 / round 2. The
driver's own round trip is 3 ms of each figure, so 3 is as low as it goes:

| | File | Without | With |
|---|---|---|---|
| Type one letter, top, median | 2 MB | 9 / 9 | **3 / 3** |
| | 10 MB | 42 / 62 | **4 / 4** |
| Type one letter, top, slowest | 2 MB | 11 / 18 | 4 / 4 |
| | 10 MB | 55 / 184 | 9 / 18 |
| Enter, top, median | 2 MB | 9 / 9 | **3 / 3** |
| | 10 MB | 44 / 41 | **4 / 3** |
| Type one letter, end, median | 2 MB | 12 / 17 | 8 / 9 |
| | 10 MB | 59 / 60 | **31 / 29** (see below) |
| Enter, end, median | 2 MB | 6 / 8 | 4 / 3 |
| | 10 MB | 46 / 32 | **4 / 4** |
| Enter, end, slowest | 10 MB | 96 / 89 | 209 / 33 |
| Fast typing, top: idle after the last key | 2 MB | 60 / 66 | 60 / 59 |
| | 10 MB | 128 / 214 | **68 / 62** |
| Fast typing, end | 2 MB | 61 / 64 | 58 / 60 |
| | 10 MB | 947 / 71 | 65 / 504 |
| Opening, until idle | 2 MB | 4,515 / 8,463 | 4,622 / 4,642 |
| | 10 MB | 26,369 / 22,770 | 23,294 / 22,776 |

- **At the top, a key at 10 MB now costs what it does at 2 MB**, and fast typing keeps up equally well at both sizes.
- **A letter at the end is only half as slow as before, and still grows with the file.** Enter there does not, and neither
  does the same letter in the editor alone (3.7 ms above). The cause was found afterwards, see "The pointer over the text".
- **Fast typing at the end has one slow round on each side** (947 and 504 ms), so these runs show no change there. The slowest
  Enter at the end (209 ms) was one key in one round. Neither was traced.
- Opening did not change; 8,463 ms is one slow round.

Two things still read the whole text: a `}` typed first on its line (to find its `{`), and bob files, whose text goes to
`bobc --serve` whole.

### The pointer over the text

*2026-12-25, after the work per key above.* The remaining 30 ms for a letter at the end of a 10 MB file was not the typing. With the
pointer over the text, Windows sends a mouse move after the key. `CppEditor::handleMouseMove` then looks for a problem
under the pointer, and `problemsAt` had every style layer brought up to date for that: all 2 million colour ranges moved
along with the edit, to look at one offset. Stack samples of the IDE's UI thread while typing there showed it: 32 of 52 busy
samples were in the mouse move.

It now asks each layer for the ranges at that offset only (`TextControl::styleRangesAt`). In a test at 10 MB, the lookup right after a
typed letter took **0.002 ms**, against 115 ms for bringing the layers up to date.

**In the IDE**, `codetools_bench_gui`, cpp_codetools `8b20456` with newui `3906eff`, without and with this fix, in turns, as above.
Milliseconds, round 1 / round 2:

| | File | Without | With |
|---|---|---|---|
| Type one letter, end, median | 2 MB | 9 / 9 | **3 / 4** |
| | 10 MB | 34 / 36 | **3 / 4** |
| Type one letter, end, slowest | 2 MB | 11 / 13 | 5 / 9 |
| | 10 MB | 63 / 57 | **21 / 12** |
| Type one letter, top, median | 2 MB | 3 / 3 | 3 / 4 |
| | 10 MB | 4 / 4 | 4 / 3 |
| Enter, end, median | 2 MB | 4 / 3 | 4 / 3 |
| | 10 MB | 4 / 4 | 3 / 3 |
| Enter, end, slowest | 2 MB | 9 / 9 | 417 / 4 |
| | 10 MB | 270 / 225 | 6 / 5 |
| Fast typing, top: idle after the last key | 2 MB | 67 / 68 | 76 / 72 |
| | 10 MB | 68 / 68 | 69 / 67 |
| Fast typing, end | 2 MB | 69 / 68 | 71 / 67 |
| | 10 MB | 66 / 70 | 65 / 66 |

- **A letter now costs the same at the top and the end, at 2 and at 10 MB**: 3 to 4 ms, of which 3 are the driver's.
- Single slow keys remain: one Enter took 417 ms at 2 MB with the fix, others 225 to 270 ms at 10 MB without it. They were not traced.

### Page Down

*2026-12-25.* Page Up / Page Down are new in newui's `TextControl`. `codetools_bench_gui`, 30 presses from the top of the file with the new
keys, milliseconds from the key to the app being idle, round 1 / round 2 (the driver's own round trip, 3 ms, included):

| File | Median | p95 | Slowest |
|---|---|---|---|
| 2 MB | 15 / 15 | 19 / 26 | 31 / 31 |
| 10 MB | 6 / 6 | 17 / 17 | 34 / 31 |

It does not grow with the file. Why 2 MB takes longer than 10 MB was not looked into. There is no "before": the key did nothing.

## Large-file mode

*2026-12-26.* Every pass ran on a file of any size. Now two limits (Options > Text Editor > Large Files, in MB of text,
0 for none) turn work off:

| Text larger than | Off |
|---|---|
| 8 MB (`editor.largeFileAnalysisMB`) | libclang and bob: errors, completion, hover, Go to Definition, Rename, highlighted uses, and the file's symbols in the project index |
| 64 MB (`editor.largeFileColorsMB`; 20 until step 6) | those, and colors, folding and bob's breadcrumb |

A line above the text says what is off, with "Turn on" for that file (`EditorNotice`). It is there
rather than in the status bar as first planned, because it stays and has the button. F12 and Ctrl+Space say it in the IDE's status bar. The size is checked when a file is
loaded and when an edit takes it past a limit; getting smaller brings nothing back until a reload.
The code is `CppEditor::Analysis`.

What the limits are based on: `LargeFileCosts` in `unittests/test_editor_large_files.cpp`, Release, one run each in a process of its
own. Loading a generated file with all passes one after the other on one thread and the first layout, and the memory it adds:

| File | Everything | Colors only | Neither |
|---|---|---|---|
| 2 MB | 2.4 s, 451 MB | 0.5 s, 352 MB | 0.3 s, 184 MB |
| 5 MB | 5.6 s, 1,140 MB | 1.3 s, 902 MB | 0.8 s, 453 MB |
| 8 MB | 8.4 s, 1,789 MB | 2.2 s, 1,430 MB | 1.3 s, 721 MB |
| 10 MB | 11.7 s, 2,214 MB | 3.3 s, 1,752 MB | 1.9 s, 902 MB |
| 20 MB | not measured | 5.9 s, 3,563 MB | 3.2 s, 1,797 MB |
| 50 MB | not measured | not measured | 9.4 s, 4,473 MB |

- libclang is most of the time, colors half of the memory. Both grow in step with the file, so there is no natural limit: 8 MB keeps
  a very large Windows header (MsHTML.h, 7.4 MB) analyzed. At 20 MB typing with colors is still fast (below);
  the limit is there for the memory.
- These memory figures are from before the next section; so are the ones below.
- "Turn on" is for the editor only: the index leaves the file out as long as it is over the limit (`ProjectIndex::setMaxFileSize`). What it
  knew from before stays until the file changes. A new limit reaches the index when the folder is opened again.

**Opening in the IDE**, Release: a folder with one file, its tab restored at the start. Seconds from starting the program, round 1 / round 2,
and private memory once it is quiet. "Quiet" is the last time the process was busy:

| File | Limits | Text on screen | Quiet | Memory |
|---|---|---|---|---|
| tiny | on | 0.45 | 0.5 | 124 MB |
| 2 MB | on (nothing is over them) | 0.9 | 2.3 | 707 MB |
| 10 MB | none | 2.7 / 2.7 | 28.6 / 28.1 | 3,057 / 3,059 MB |
| 10 MB | on: colors only | 2.6 / 2.7 | **3.6 / 3.7** | **1,952 / 1,953 MB** |
| 20 MB | on: colors only | 4.9 / 5.1 | 7.0 / 7.1 | 3,854 / 3,851 MB |
| 50 MB | on: neither | 11.9 / 11.7 | 11.9 / 11.7 | 5,048 / 5,047 MB |

(tiny and 2 MB: one run.) At first the limits changed nothing here, as the project index parsed the file with libclang all the same; that is why
they apply to it too.

**Typing in the IDE**, `codetools_bench_gui` as in the tables above, in a comment, milliseconds, round 1 / round 2 (3 of each are the driver's).
Measured before the index had the limit:

| | 10 MB, no limits | 10 MB | 20 MB | 50 MB |
|---|---|---|---|---|
| Type one letter, top, median | 3 / 4 | 4 / 4 | 6 / 6 | 6 / 7 |
| Type one letter, top, slowest | 7 / 12 | 12 / 10 | 7 / 18 | 41 / 40 |
| Type one letter, end, median | 4 / 4 | 4 / 4 | 6 / 6 | 6 / 6 |
| Enter, top, median | 4 / 4 | 4 / 4 | 7 / 6 | 6 / 7 |
| Fast typing, top: idle after the last key | 66 / 63 | 63 / 59 | 56 / 64 | 62 / 62 |
| Page Down, median | 5 / 4 | 3 / 3 | 4 / 5 | 3 / 3 |

So 50 MB is usable now, and colors at 20 MB don't slow typing. What a large file still costs is opening it and its memory.

## Memory

*2026-12-26.* Two things took nearly all of a large file's memory, and neither was needed for lines that are not on screen:

- **A DirectWrite layout for every line**, about 2 KB each. A line now keeps what was measured (height, width, baseline), and its layout is made again
  when it is drawn or hit-tested; the last 512 at most are kept (`TextLayoutEngine::Impl::madeFor()`, `text_win32.cpp`). The Mac and Linux layouts are as they were.
- **Every colored token three times**: the styled range, its layer's color run, and the control's. Now only the range is stored; a `TextControl` looks up
  the colors of the lines it draws (`visibleColorRuns()`). `colorRuns()` still lists all of them, made when asked for.

Drawing a selection also covered all of it, however far off screen; now only the lines that show.

The IDE, measured like the opening table above (private memory once quiet, and the highest it was; both rounds):

| File, limits on | Before | After | Highest before | Highest after | Quiet before | Quiet after |
|---|---|---|---|---|---|---|
| tiny | 122 MB | 122 / 121 MB | 132 MB | 129 / 131 MB | 1.1 s | 0.4 / 0.6 s |
| 2 MB | 707 MB | **415 / 416 MB** | not noted | 458 / 458 MB | 2.3 s | 2.3 / 2.3 s |
| 10 MB | 1,950 MB | **476 / 476 MB** | 1,980 MB | 714 / 714 MB | 3.6 s | 3.4 / 3.4 s |
| 20 MB | 3,850 MB | **822 / 822 MB** | 3,911 MB | 1,393 / 1,391 MB | 7.0 s | 6.4 / 6.3 s |
| 50 MB | 5,048 MB | **1,024 / 1,023 MB** | not noted | 2,105 / 2,104 MB | 11.8 s | 10.5 / 11.8 s |
| 10 MB, no limits | 3,058 MB | 1,633 MB | not noted | 1,765 MB | 28.3 s | 28.0 s |

The editor alone (`LargeFileCosts`, memory added): 10 MB with colors 1,752 -> 364 MB, without 902 -> 171 MB; 50 MB without 4,473 -> 838 MB.

Dropping the layouts first made the colors' arrival slower (1.7 s instead of 0.5 s on the UI thread at 10 MB): laying out an italic line took 58 us instead of 16.
Most likely DirectWrite drops a font that no layout uses, and the kept layouts had held the italic one. The latest layouts with font runs are kept
for that reason; it is 0.4 s now.

**Typing did not change.** `codetools_bench_gui`, in a comment, limits on, the IDE before (`a03c187`, newui `ecab380`) and after, in turns, letters 100 ms apart,
milliseconds, round 1 / round 2 (about 2.5 of each are the driver's):

| | File | Before | After |
|---|---|---|---|
| Letters back to back, median | 10 MB | 3.4 / 3.5 | 3.5 / 3.5 |
| | 50 MB | 5.0 / 16.0 (see below) | 4.5 / 5.2 |
| Letters 100 ms apart, top, median | 10 MB | 3.5 / 3.5 | 3.5 / 3.5 |
| | 50 MB | 5.9 / 22.8 | 5.9 / 6.0 |
| Letters 100 ms apart, end, median | 10 MB | 4.0 / 3.5 | 3.5 / 3.6 |
| | 50 MB | 5.0 / 9.6 | 4.0 / 4.1 |
| Enter, back to back, median | 10 MB | 3.5 / 3.5 | 3.5 / 4.0 |
| | 50 MB | 5.0 / 12.5 | 6.0 / 5.9 |
| Page Down, median | 10 MB | 3.0 / 3.6 | 3.5 / 3.3 |
| | 50 MB | 3.1 / 5.0 | 3.2 / 3.0 |
| Fast typing, top: idle after the last key | 10 MB | 59 / 66 | 72 / 59 |
| | 50 MB | 64 / 70 | 70 / 62 |
| Opening from the explorer, until idle | 10 MB | 2,408 / 2,344 | 2,074 / 2,065 |
| | 50 MB | 11,574 / 15,316 | 10,119 / 10,152 |

The second 50 MB round of the version before was slow in nearly every step; it was not traced, so do not count it as a gain. An earlier
run of the new version alone had 9 to 12 ms back to back at every size. This comparison did not repeat it; most likely the computer was busy.

What is left is about 17 bytes per character of text and 80 bytes per colored token (two strings in `TextStyleRange`). The highest figure is
while loading; where that goes has not been looked into.

## Opening without measuring every line

*2026-12-26.* At 50 MB the first layout was 10.2 of the 11 s: DirectWrite measuring 2.7 million lines one at a time took 8.0 s, making the lines 0.8 s, and a second
layout of the whole text for nothing 1.1 s. (Filling an empty text goes through the code for an edit, whose check for changed font runs took "all lines" for "too many".)

In a font whose characters are all equally wide, a line of printable ASCII and tabs that fits in one row is as wide as its columns, and as high as any other. Those lines are
now worked out (`TextLayoutEngine::Impl::measureFixedPitch()`, `text_win32.cpp`), bold and italic too where the font has them equally wide. Everything else still gets a DirectWrite
layout: other characters, other fonts or sizes in the line, lines that may wrap. The result is exact, so nothing moves later. The second layout is gone on every platform.

`editor_bench.py open`, as in the table at the top (after: one round, as another program took the whole CPU during the second; tiny and 2 MB two):

| | File | Before | After |
|---|---|---|---|
| Text on screen | tiny | 0.4 / 0.4 s | 0.5 / 0.4 s |
| | 2 MB | 0.8 / 0.9 s | **0.5 / 0.5 s** |
| | 10 MB | 2.6 / 2.5 s | **0.7 s** |
| | 50 MB | 11.0 / 10.8 s | **1.95 s** |
| Settled | 2 MB | 2.4 / 2.4 s | 2.3 / 2.3 s |
| | 10 MB | 3.6 / 3.5 s | **1.2 s** |
| | 50 MB | 11.0 / 10.8 s | **1.9 s** |

Memory is the same. **It does not help** with a proportional font, or lines with accents or other scripts: those take as long as before. Mac and Linux still measure every line.

## Where the time goes, 2026-12-26

A profile (4,000 samples a second, Release with debug info, after the opening change above; how: [benchmarks.md](benchmarks.md#profiling)). Milliseconds of CPU.

**Fast typing at the top of the 10 MB file**, three times 40 letters 33 ms apart. The picture was final 611, 585 and 600 ms after the last letter: the 50 ms the pass waits, plus the pass.

| Highlight worker: 3 passes, 1,409 ms (470 each) | ms | Share |
|---|---|---|
| Lexing the whole text | 743 | 53% |
| Building the `TextStyleRange`s | 464 | 33% |
| Folds (`cppFoldsFor`, its own work without the lexing it calls) | 124 | 9% |
| Expanding the layer | 77 | 5% |
| Copying the text | under 5 | 0% |

| UI thread: about 120 letters and 3 results, 664 ms | ms | Share |
|---|---|---|
| Painting, DirectWrite included | about 304 | 46% |
| Layout | 85 | 13% |
| A pass's result arriving (`applyColors`), 29 each | 86 | 13% |
| - of it the status bar's problem list: copies the text and finds its lines | 51 | 8% |
| - of it `setStyleLayer` | 25 | 4% |
| Folds moved and looked through on each letter | 25 | 4% |

| Top functions, exclusive | Highlight worker | | UI thread |
|---|---|---|---|
| `std::_Uninitialized_move` (range vectors growing) | 16% | Windows kernel | 17% |
| `ntdll` (heap) | 9% | `vcruntime140` (memory copies) | 10% |
| Windows kernel (new memory) | 8% | `PieceTree`'s `visitRange` | 7% |
| `cppFoldsFor` | 8% | `dwrite` | 6% |
| `lex::LexerBase::next` | 8% | `ntdll` (heap) | 6% |
| `lexLine` | 7% | `ucrtbase` | 6% |

| Top functions, inclusive | Highlight worker | | UI thread |
|---|---|---|---|
| `analyzeCpp` | 87% | `RootView::repaint` | 52% |
| `appendStyleRanges` | 68% | `TextControl::paint` | 35% |
| `SyntaxHighlighter::spans` | 36% | `TextRenderer::drawLayouts` | 29% |
| range vectors growing (`_Emplace_reallocate`) | 28% | `applyColors` | 13% |
| `cppFoldsFor` | 19% | `TextLayoutEngine::update` | 13% |

**Opening until quiet**

| | 10 MB | 50 MB (no colors) |
|---|---|---|
| **UI thread** | 576 ms | 1,620 ms |
| The first layout | 244 (42%) | 1,134 (70%) |
| DirectWrite: nearly all is loading the list of fonts, once per program | 158 (27%) | 146 (9%) |
| Painting | 19 | 18 |
| Copying the text | 6 | 30 |
| `setStyleLayer` | 4 | 0 |
| Other | 142 | 293 |
| **Highlight worker** | 551 ms | none |
| Lexing | 320 (58%) | |
| Building the ranges | 168 (31%) | |
| Folds | 36 (7%) | |
| Expanding the layer | 26 (5%) | |

- **Lexing and the ranges it produces are 86 to 89% of a highlight pass.** Copying the text is not worth mentioning.
- **The folds are next**: `cppFoldsFor` goes over the whole text on every pass, and part of the lexing above is for it (19% of the pass with it). Without a change there a pass
  at 10 MB cannot get below about 40 to 90 ms, however fast the colors are.
- **The status bar's problem list costs the UI thread 17 ms each time colors arrive**, at any edit, as it copies the whole text even with no problems to show.
- Kernel time under a function counts as that function's. The linker folds identical functions into one, so a name can stand for another with the same code.

## Colors without whole-file work, 2026-12-26

Step 6. Until now each pause in typing lexed the whole text, made a `TextStyleRange` (two strings) per token and replaced the control's whole layer of them. Now:

- **One highlighter per document** (`lex::DocumentHighlighter`, in `HighlightDocument`, used by one worker thread at a time). It is told of each edit, keeps only the lexer's state
  before and after each line (8 bytes a line), and lexes from the edited line until the state is what it was. The text is read from the snapshot a few hundred lines
  at a time; nothing copies it whole for C++ (CMake's and bob's folds still do, once typing pauses).
- **The lines on screen first**, then 2,000 lines at a time, looking for new edits in between. Colors come 10 ms after an edit, without waiting for a pause; squiggles
  and folds still wait for it.
- **A color is 8 bytes a token** (`newui::text::TokenRuns`: offset, length, a style's number, in blocks), drawn under the style layers (`TextControl::setTokens`). They are in newui, not in
  codetools with runs given on request, because newui already moves everything on the text along with the edits and draws only what is visible; a second copy outside would have to do both again.
- **C++ folds** come from marks the lexed lines leave (braces, comments, `#if`), so they need no pass of their own.
- **Handed over in steps** of about 5 ms, the lines on screen first even if the view has jumped since. Without that, `/*` at the top of 10 MB held one letter up for 317 to 367 ms: the comment's italics
  reached the layout all at once. `EditedRuns` (the font runs) is in shared blocks now, so replacing some does not copy them all.
- The status bar's problem list asks the snapshot for its lines instead of copying the text.

Two lexer bugs came out of the tests, which compare with lexing the whole text after random edits: C++, a `\` typed on an empty line after a continued one did not recolor
the next line; CMake, an unquoted argument with a `"` in it could run on past its line.

**In the IDE**, `editor_bench.py`, before / after in turns, one session at 60 Hz (a frame is 17 ms). Before: the opening change above. Colors on at every size:

| | File | Before | After |
|---|---|---|---|
| 40 letters 33 ms apart, top: the picture is final after the last | 2 MB | 180 ms | 77 / 95 ms |
| | 10 MB | 578 ms | 79 / 60 ms |
| | 20 MB | 1,429 ms | 60 / 60 ms |
| | 50 MB | not caught: later than the 3 s looked | 44 / 45 ms |
| The same at the end | 2 MB | see below | 60 / 60 ms |
| | 10 MB | 594 ms | 77 / 95 ms |
| | 20 MB | 1,378 ms | 62 / 44 ms |
| | 50 MB | not caught | 44 / 43 ms |
| `/*` on line 1, letters right after it: median (slowest) | 10 MB | 18 (19) ms | 18 (49) / 17 (51) ms |
| `/*`, 40 letters, Ctrl+End: the end is final after the last letter | 10 MB | 583 ms | 67 / 68 ms |
| Opening until quiet | 2 MB | 2.8 s | 2.4 / 2.4 s |
| | 10 MB | 1.3 s | 1.0 / 0.9 s |
| | 20 MB | 2.1 s | 1.5 / 1.5 s |
| | 50 MB | 4.6 s | 2.8 / 2.8 s |
| Memory when quiet | 2 MB | 427 MB | 403 / 397 MB |
| | 10 MB | 488 MB | 364 / 365 MB |
| | 20 MB | 830 MB | 582 / 576 MB |
| | 50 MB | 1,869 MB | 1,205 / 1,201 MB |

- One letter, Enter, Page Down, the wheel and Ctrl+End take one frame before and after, at every size, but for Enter at the top of 50 MB: 34 ms before, 18 after.
- In that "before" run two letters at the end of the 2 MB file got no answer, and its fast typing there (12 ms) cannot be right. An earlier session has 178 and 179 ms for it.
- **`/*` until the whole file is final**, without the IDE around it (Release, one run): 0.4 s at 2 MB, 1.6 s at 10, 3.0 s at 20, 9.3 s at 50. The UI thread was never busy for more than 8 ms at a
  time (12 at 50 MB; 25 when the `/*` went again). What is on screen does not wait for it.
- **The limit for colors is 64 MB now** instead of 20: at 50 MB they cost about 200 MB of memory and 1 s of opening until quiet, and typing is no slower.

**The profile again** (fast typing at the top of the 10 MB file, three times 40 letters; milliseconds of CPU):

| | Before | After |
|---|---|---|
| Highlight worker | 1,409 | about 67 |
| - lexing | 743 | 38 |
| - building the ranges, expanding the layer | 541 | 0 |
| - folds | 124 | about 16 |
| UI thread | 664 | 870 |
| - painting, without DirectWrite | 198 | 317 |
| - DirectWrite | 106 | 167 |
| - layout | 85 | 119 |
| - copying the text | 30 | 29 |
| - replacing layers | 26 | 0 |

The UI thread does more, 1.7 ms a letter: probably because colors now come while typing goes on, so a letter is often painted twice, where it used to wait for the pause.
At the top of the worker's list were growing range vectors and the heap; now it is the lexer itself. On the UI thread it is still Windows' kernel (18%), memory copies (8%) and `dwrite` (7%).

## What is left

Folds (about 90,000 at 10 MB) and line annotations are still
moved one by one on each edit; that was under 0.5 ms.

**The "Opening, until idle" figures above (4.5 s at 2 MB, 23 s at 10 MB) are wrong**: nearly all of it was `codetools_bench_gui` reading the whole
text back from the IDE, a byte at a time. Fixed 2026-12-26 (`GuiDriver`, `gui_bench.cpp`); a 10 MB file is on screen in 2.7 s, 1.9 s of it the first layout
of all lines. The memory figures of that tool were too high for the same reason. The macOS code has not been compiled or run.

## Next steps

1. Done 2026-12-25: the per-key work no longer grows with the file, apart from the folds.
2. Done 2026-12-25: when only the font runs change, keep the lines and update just the ones whose runs differ.
3. Done 2026-12-25: Page Up / Page Down in newui's `TextControl` (`TextController::movePage`). The view and the caret go a page
   together, Shift selects, Ctrl and Alt are left alone. `codetools_bench_gui`'s `pageDownMs` timed a key that did nothing
   until then, so older "page down" results mean nothing.
4. Done 2026-12-26: a large-file mode, see above.
5. Done 2026-12-26: memory, see above. Next in size was `TextStyleRange`'s two strings (step 6), and what loading takes at its highest.
6. Done 2026-12-26: colors without whole-file work, see above. Left: bob's and CMake's folds and bob's outline still go over the whole text after a pause.

## Running it again

The tool, the raw results and the screenshots are in `C:\code\newui-merge\out\editor-bench` (not in git), the files in
`C:\code\newui-merge\out\bigfiles`. Leave the mouse and keyboard alone: it stops when it sees someone else's input.

```
python run.py full codetools:2mb vscode:2mb vs:2mb
```

Set `CT_EXE` to test another `codetools.exe`. The paths in `run.py` are this laptop's.

The font run tables come from `codetools_bench_gui` (see [benchmarks.md](benchmarks.md)), once per `codetools.exe`:

```
codetools_bench_gui --file <file> --exe <codetools.exe> --no-control --keystrokes 20 --key-gap-ms 250 --pages 1 --settle-ms 3000 --out <results.json>
```

Use `--settle-ms 8000` for 10 MB. For typing in a comment the file must start and end with a `//` line.
