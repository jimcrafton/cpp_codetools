# codetools design: overview

For programmers working on this repository. It explains how the code is put together today and why; the plan docs in the
[docs index](../README.md) hold the history, the measurements and the work still to do.

| Page | What it covers |
|---|---|
| This page | The parts, the principles, how one action travels through the code |
| [libraries.md](libraries.md) | The libraries under the IDE, what each may depend on, their main types |
| [ide-shell.md](ide-shell.md) | The window, controllers, commands, panels, state on disk |
| [editors-and-language.md](editors-and-language.md) | The editors, highlighting, libclang sessions, the index, edits and undo, bob |
| [build-debug-git.md](build-debug-git.md) | Build backends, running, the debugger, git |
| [automation-and-safety.md](automation-and-safety.md) | MCP, the Claude panel, Python, the terminal, and what may happen without asking |
| [developing.md](developing.md) | Building, testing, and step-by-step recipes for common changes |

The coding rules (ownership of views, naming, error checks) are in [CLAUDE.md](../../CLAUDE.md). These pages explain them but
do not replace them.

## The parts

```
                 codetools.exe  (ide/)                       cppoutline   testharness   VSIX (frozen)
                       |                                          |            |            |
     +-----------------+------------------+                       |            +-----+------+
     |                 |                  |                       |                  |
 nativeeditcontrols_core          feature libraries               |     nativeeditcontrols_core
 editors, explorer, Designer,     cppbuild  git  claudepanel      |
 class diagrams, debug panels     scripting  mcp                  |
     |                                    |                       |
     +---- cpptools  cpptools_codegen  cpptools_analysis  cppdebug  cmakemodel  classmodel  lex  paths
     |
   newui (3rdparty/newui: windows, views, layout, text, docking; Blend2D)
```

- **`ide/`** is the application. It owns the window, the commands and the panels, and connects everything else.
- **`extension/NativeEditControls/`** holds the editors, explorer, Designer, class diagrams and debugger panels. Despite the
  folder's name it is shared code: it builds as the object library `nativeeditcontrols_core`, which the IDE, `testharness`, the
  unit tests and the frozen Visual Studio extension all use. Its namespace, `CodeToolsVsix`, is also historical.
- **`include/`, `src/`** hold the libraries. They have no views (`claudeview`, a small part of the Claude panel, is the one
  exception) and most can be tested without a window.
- **`newui`** is the author's own UI framework, in its own repository, checked out into `3rdparty/newui`.

These programs ship beside `codetools.exe`:

| Program | Job |
|---|---|
| `codetools_profile.exe` | Lists the functions a CPU recording's time went to, and makes a `.ctprofile` of a Windows trace. Not for the IDE's own process: DbgHelp, which it reads PDBs with, is the debugger's there |
| `codetools_collector.exe` | Records a program's CPU use and writes the `.ctprofile`. A process of its own, as it stops the program's threads for moments and must end in order; the IDE asks it to stop, never kills it |
| `codetools_mcp.exe` | Lets an MCP client talk to the running IDE: relays stdio to the IDE's named pipe |
| `codetools_askpass.exe` | Started by git when it needs a password; asks the IDE to show the prompt |
| `claude/python/python.exe` | The bundled CPython 3.13; runs the Claude panel's sidecar, and its DLL is embedded for scripting |

## Principles

**Never block a keystroke.** Parsing, indexing, builds, git and searches run off the UI thread. An answer that arrives for text
that has since changed is dropped, or moved through the edit when that is safe.

**The text is the truth.** Class models, diagrams, the index and the Problems list are derived from the code and can be thrown
away. A diagram edit is a text edit. The analysis reads editors' unsaved text ahead of the file on disk.

**One way to do each thing.** A menu item, a key, a toolbar button and the command palette all name a command id. An MCP tool and
a Python call go through the same host interface. An edit from any of them lands in the editor's own undo stack.

**Say what isn't known.** Find References lists what it could not search. A CMake edit that can't be made safely is refused with
the reason. Neither guesses.

**A folder from somewhere else is not trusted.** What a cloned repository contains cannot grant permissions, start programs when
it is opened, or lead the IDE to another computer. See [automation-and-safety.md](automation-and-safety.md).

**Use real tools.** The user's own `git.exe`, `cmake`, Ninja and compiler do the work, so results match the command line. For C++
analysis the IDE uses libclang and Clang's libraries directly, not clangd.

## Following one action: Ctrl+Shift+B

1. newui's `UIInputManager` matches the key to an `Action`, which `CommandsController` registered for `build.build`.
2. `CommandsController::run("build.build")` checks the command is enabled, then calls the function `BuildController` gave it.
3. `BuildController` saves the open documents and calls `build::BuildSession::start(Action::Build, ...)`.
4. The session's worker thread asks the folder's `build::Backend` for the environment and the steps, and runs each one as a
   `build::Process`. The backend's `OutputParser` turns lines into `build::Diagnostic`s.
5. The UI polls the session's `version()`. When it changes, the Build panel, the Problems list and the status bar are refreshed, and
   errors are marked in the open editors.
6. `CommandsController::invalidate()` makes the toolbars read their enabled states again.

The MCP tool `build_run` and Python's `codetools.build()` enter at step 3, through `scripting::BuildHost`.

## Threads

| Thread | What runs there |
|---|---|
| UI (main) | Every view, controller and model; `newui::RunLoop` |
| Highlight and analysis workers | Lexing, libclang parses for the open files |
| Completion worker, one per kept file | `CompletionUnit`'s own translation unit |
| Index workers | `cpptools::ProjectIndex::indexFiles`; by default all cores but one |
| Build worker | `build::BuildSession`, one run at a time |
| Debugger engine | All dbgeng calls, inside `dbg::DebugSession` |
| bob | `build::BobAnalysis`, with a large stack |
| MCP pipe, one per client | Reads requests; most tools are then run on the UI thread |
| Script | A Python run; calls into the IDE are handed to the UI thread |
| Sidecar reader | Lines from the Claude panel's Python process |

Rules that keep this workable:

- Views, controllers and models are touched on the UI thread only. Workers hand results over with `RunLoop::post`.
- Work posted under an owner is cancelled with `cancelPosts(this)` in `beforeDestruction()`, so it can't reach a freed object.
- `BuildSession`, `Backend`, `DebugSession` and `CodeIndex` say in their headers that any thread may call them. Assume a class
  can't be called from other threads unless its header says it can.
- For a queue of jobs in a controller, use `ide/WorkerThread.h` and stop it in `shutdown()`.

## Platforms

Windows only for now: Win32, dbgeng and ConPTY. OS calls sit behind small seams (`paths`, `mcp/pipe`, `build/process`, `dbg/session`)
so a port is possible. newui already has Linux and macOS ports. What remains is feature 36 in the
[roadmap](../feature-roadmap.md); the main obstacle is that each editor tab is a native child window.
