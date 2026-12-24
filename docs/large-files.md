# Large files: codetools against VS Code and Visual Studio

*Measured 2026-12-24, on the machine described in [benchmarks.md](benchmarks.md) (60 Hz screen).*

**In short:** codetools opens a 2 MB file fastest and in the least memory, but typing gets slow from 2 MB up and the
editor freezes at 50 MB. It was just as slow before the newui port. The fixes below make
typing about seven times faster at 2 MB and over three times at 10 MB, and remove the long freezes at 10 MB; the tables here
are from before them. VS Code and Visual Studio type at full speed at every size. Page Down does nothing in our editor.

## What was measured

Each editor was treated as a black box: real keys and wheel turns through `SendInput`, timed until the pixels of the text
area changed. That is what a person sees, and it works the same for all three. One frame is about 17 ms, so 17 is as
fast as it gets.

- **codetools**: `newui-port-merge` at `2b28686` plus the terminal fixes, newui `port-merge` at `9074fec`, Release.
- **VS Code** 1.131.0: a fresh profile, no extensions, so colouring only and no C++ analysis.
- **Visual Studio** 2026 Community 18.10: its own settings (`/rootsuffix EditorBench`), the file opened on its own, C++ IntelliSense on.
- **Files**: generated C++ (repeated small classes), 2 MB (89,413 lines), 10 MB (444,901) and 50 MB (2,213,253), and a
  tiny one as the control.

## Results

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

## What is left

Fast typing at 10 MB is still about 1 s behind. Known costs per key: moving the start of every later line and placing every
line (13 ms), `TextController::adjustRunsForEdit` (10 ms), copying the whole text to look at the letters before the caret,
and comparing font runs (4 ms). 50 MB was not measured again.

## Next steps

1. Make the per-key work above independent of the file's size.
2. When only the font runs change, keep the lines and update just the ones whose runs differ.
3. Add Page Up / Page Down to newui's `TextControl`. They were missing before the port too. `codetools_bench_gui`'s
   `pageDownMs` has been timing a key that does nothing, so the "page down" result in benchmarks.md means nothing.
4. Decide on a large-file mode: above some size, turn off libclang, the outline and perhaps colouring, and say so in the
   status bar.
5. Reduce memory: about 180 times the file's size at 50 MB.

## Running it again

The tool, the raw results and the screenshots are in `C:\code\newui-merge\out\editor-bench` (not in git), the files in
`C:\code\newui-merge\out\bigfiles`. Leave the mouse and keyboard alone: it stops when it sees someone else's input.

```
python run.py full codetools:2mb vscode:2mb vs:2mb
```

Set `CT_EXE` to test another `codetools.exe`. The paths in `run.py` are this laptop's.
