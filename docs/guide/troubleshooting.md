# Troubleshooting

Start with **View > Output**. Anything codetools could not do is written there.

## Code

**Only a few errors are underlined, or names aren't found.** codetools needs the project's compiler settings. Choose **Build > Configure**. Until then it
shows only syntax errors, to avoid false ones.

**Symbols or references are missing.** The project may still be read in the background; the first time takes longest. If it stays wrong, close codetools,
delete `%LOCALAPPDATA%\codetools++\index\` and open the folder again.

**A large file has no colors or errors.** That is on purpose. Use the line above the text to turn them on.

**Format Document does nothing.** The project has no `.clang-format`. Add one, or choose a fallback style in Options.

**A rename or class edit went wrong.** Choose **Edit > Undo Last Class Edit** before you do anything else. Files you changed since are left as they
are, and codetools names them.

## Building and debugging

**There are no presets or targets.** Check that you opened the folder with the `CMakeLists.txt`, not one above it. Targets appear after the first configure.

**CMake or the compiler isn't found.** Install Visual Studio's C++ tools, or add the folder with the tool under **Options > Build > Tools and Directories**.

**The linker can't open the program (LNK1104, LNK1168).** It is still running. The error in Problems names the program that uses the file: end it and
build again. If it is codetools itself, built from this project, close that window and build from another copy, or build another preset.

**A breakpoint is never hit.** Build a Debug preset, and check that the right target is selected.

**Debugging on a Mac fails.** Install Xcode there and turn on developer mode: `sudo DevToolsSecurity -enable`.

**My program waits for input that I can't give.** Ctrl+F5 on this computer gives it no keyboard. Run it in the Terminal. On a host you type to it in
the Terminal panel's Program tab, but not under F5 on a Mac.

**Linux code shows errors, or `#ifdef __linux__` is faded.** Pick the host in the Build Host toolbar and build once: the editors need its headers and
compile commands. If it stays, Output says why after "remote:". Building again picks up a library you installed there.

**My change isn't on the host.** The status bar says what waits. Without a connection, use Tools > Connect to Host...; if it says *changed on both sides*,
use Tools > Merge Changes on Host.... Output lists files that aren't sent, such as those git ignores there.

**"This folder is built on ...: connect first".** The open folder is a copy of one on a host, and only that host builds it. Use Tools > Connect to Host....

**A change on the host doesn't show up here.** Output says so when the host can't tell codetools of changes: they then come within several seconds
instead of at once. That is so on network drives, on Windows' own drives in WSL (`/mnt/c`), and when Linux has no more file watches
(`fs.inotify.max_user_watches`). A file that a program keeps open for writing comes once it is closed. What git ignores there never comes.

**My program crashed on the host.** Start it with F5 to stop at the crash, or open what it left: **Debug > Open Core Dump on Host...**. When there is none,
turn on **Options > Remote Hosts > Keep core dumps** and run it again.

**"This codetools has no helper program for ...".** codetools comes with one for Linux hosts with the same kind of processor as the PC it was built on,
and one for Macs with Apple silicon if it was built with zig. For another processor, get the source there, with newui in `3rdparty/newui`, and run `mkdir agents`, then `sh src/agent/build.sh agents` (it needs CMake and a C++ compiler). Copy the
`codetools_agent-...` file it makes into the `agents` folder beside `codetools.exe`.

## Git

**My change isn't in the list.** Save the file.

**Git says the folder belongs to someone else.** This is git's own safety check. If you trust the folder, run in the Terminal:
`git config --global --add safe.directory <folder>`

**No branch or changes in a folder on a host.** Connect first. If you are, Output says why: git is missing there, or the folder isn't the
repository's top.

**A file filter or LFS file shows up as changed.** The repository uses a program codetools doesn't run by itself. If you trust the project, choose
**Git > Trust This Folder's Git Settings**.

## Claude

**The panel doesn't start.** Sign in with Claude Code, and check that codetools wasn't started with `--no-mcp`. **View > Claude Log** shows what happened.

**It stopped at a limit.** Wait until the time shown in **View > Claude Usage**. codetools doesn't switch to paid usage.

**It waits.** Look for a card in the panel or a question in the bar at the top of the window.

**Another tool can't connect.** Check that it runs as the same Windows user, and look at the MCP policy in Options.

## The window

**A panel is gone.** Open it from the **View** menu, or choose **View > Reset Layout**.

**I want to start clean.** Run `codetools.exe --no-restore` to start without the last folder.

## Not there yet

- Panels for threads, memory, registers and disassembly, and conditional breakpoints
- A test explorer
- Git in a part of a repository on a host, and Mac hosts
- Linux and macOS

Plans are in the [roadmap](../feature-roadmap.md).
