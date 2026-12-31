# Hand-off: moving to another computer

*Written 2026-12-30. What a fresh checkout, or a Claude session that starts with no memory, doesn't know by itself. Update or delete it once
the move is done.*

## Where the work stands

- **Remote hosts (feature 41):** RH-0 to RH-3 and the debugger interface of RH-4 are committed; `dbg::DapSession` is built and tested. Next is F5 on the
  host, only when the user says so. Details and one open design point: `remote-host-plan.md`, "Where RH-4 stands".
- **Installer (feature 40):** done. The MSI has never been installed anywhere; it waits for a clean PC.
- **Crash containment test:** fixed; cause in `ide-plan.md`, "libclang quarantine".
- **GUI tests not run since they or the code changed:** `CodetoolsRunGui.ACrashInLibclangStopsOneFileUntilItsTextChanges` (its pragma changed),
  the other `CodetoolsRunGui.*` and `guitest/codetools_debug_tests.cpp` (debugger interface).
- **Release build:** the last one is older than the debugger interface change.
- **Seen, not fixed:** `McpPipe.FinishedClientThreadsAreJoined` sometimes fails when the computer is very busy (a 20 ms wait in the test).
- Waiting for the user's own look: the merge editor and its Ask Claude, a real prompt through their `claude.exe`, an SSH key on a real git site.
- Status of everything else: `feature-roadmap.md` and `bluesky/project-tracker.xlsx`.

## Setting up the other computer

1. Clone this repo and `newui` (into `3rdparty/newui`, branch `main`; configuring fetches it if it's missing).
2. LLVM + Clang 23.1.2 built from source, Release and Debug installs. The old computer has both
   packed as `D:/code/llvm-23_1_2.tar.gz` (1.1 GB) and `llvm-23_1_2_debug.tar.gz` (3.9 GB): unpack them into `D:/code`.
3. Clone `bob` (tooling libraries, tests) and `winstaller` (needs a built `out/ninja/ninja-release/winstaller.exe`). Without bob, its analysis is off.
4. If they aren't in `D:/code`, configure with `CPPCODETOOLS_LLVM_ROOT`, `CPPCODETOOLS_LLVM_ROOT_DEBUG`, `CPPCODETOOLS_BOB_ROOT` and
   `CPPCODETOOLS_WINSTALLER_ROOT`.
5. Visual Studio 2026 with C++ and its CMake, and Python. For the remote tests: WSL with a C++ compiler and CMake, which build the agent.
6. `build/` and `out/` are not copied: configure and build again (`CLAUDE.md`, "Build").

**Not in git, so copy by hand if wanted:** Claude's notes, `%USERPROFILE%\.claude\projects\D--code-cpp-codetools\memory` (the folder name comes from
the checkout's path, so another path needs another name); `.claude/` and `.mcp.json` here; the untracked notes in the root (`todo.txt`,
"Working Copy of todo.txt", `Untitled.ctdiagram`); bob's untracked `CLAUDE.md`; codetools' own settings and host list.

## Working agreements that aren't in CLAUDE.md

- Stop and report after each step; the next one starts when the user says so.
- ASCII only in C++ source text; short comments; string and path helpers go in newui's `utils.h`; JSON through newui's json5.
- Options rather than environment variables, and no hard-coded locations the user might want to choose.
- Dialogs and window parts come from `.newui` files, with `UIColorRole` names for colors. No raw Win32 `::SetFocus`.
- No unit tests that fake keyboard or mouse input: that is `guitest`'s job. A test of paint state doesn't prove that something looks right.
- Never cause a paid Claude call by accident (the live Claude tests stay off), never ship `claude.exe`, never install an MSI on a work computer.
- `D:/code/bob` and `D:/code/winstaller` are read-only for Claude; their changes come from other sessions.
- A changed feature also updates its doc, the roadmap and the tracker (close it in Excel first).
- Check that no `codetools.exe` of the user's is running before a Release build.
