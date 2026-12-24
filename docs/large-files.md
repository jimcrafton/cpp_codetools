# Large files: codetools against VS Code and Visual Studio

*Measured 2026-12-24, on the machine described in [benchmarks.md](benchmarks.md) (60 Hz screen).*

**In short:** codetools opens a 2 MB file fastest and in the least memory, but typing gets slow from 2 MB up and the
editor freezes at 50 MB. VS Code and Visual Studio type at full speed at every size. Page Down does nothing in our editor.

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
- 2 MB being slower than 10 MB is not explained. One guess: at 2 MB the background passes finish between two keys, so
  their results are applied just as the next key arrives.
- Fast typing (40 keys, 33 ms apart) was measured too, but those figures are wrong when the editor freezes and are left out.
- Memory adds up each process's private bytes.

## Not known yet

- **Whether the newui port made typing slower.** `CppEditor`, `CompletionController` and `HighlightController` now call
  `newui::toWideString(...text())` in many places, and each call copies the whole document. Before the port they could
  use the text directly. To find out: build `master` at `14b456f` with newui `ab912bf` and run the same benchmark.
- **Where the UI thread's time goes.** Not profiled; the places below come from reading the code.

## Next steps

1. Run the comparison with the pre-port build.
2. Profile typing in `big_2mb.cpp`. Look first at the whole-document copies on the UI thread (completion, occurrences,
   auto-indent, the status bar's problems), and at `applyColors` / `applyOverlay` when a pass lands.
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
