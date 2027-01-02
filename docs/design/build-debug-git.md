# Build, debugger and git

## Building

`build::Backend` (`include/build/backend.h`) says *what* to run; `build::BuildSession` runs it. A backend knows a kind of project:

| Backend | Recognised by | Choices | Targets |
|---|---|---|---|
| `CMakeBackend` | CMake presets, or a `CMakeLists.txt` | Build presets, and configure presets without one | From the File API reply |
| `BobBackend` | `bob.json5` | Profiles | From `bob.json5` |

`detectBackend(folder)` picks one. A backend supplies the choices, the targets, the environment, the steps of an action and an
`OutputParser`. A `BuildStep` is a command to run or a function to call; a run stops at the first step that fails.

`BuildSession` owns the worker, cancelling, the output (the last 50,000 lines), the problems and the selected preset and target. It is
thread-safe and doesn't notify anyone. Readers compare `version()`, so the UI, MCP and Python can all follow it the same way.

Details worth knowing:

- **`build::Process`** runs a child in a job object at below-normal priority. Cancelling ends the whole tree. It waits
  for output and for the end of the process at once, so output arrives at once and a compiler helper that outlives the build can't keep the run open.
- **The Visual Studio environment** is captured once from `vcvars64.bat` and cached (`devenv.h`).
- **Every configure** first writes a File API query and asks for `compile_commands.json`.
- **A folder with a `CMakeLists.txt` but no presets** gets built-in `default-debug` and `default-release`, in `out/build/<name>`.
- **`DiagnosticParser`** understands MSVC, clang, gcc, the linker, CMake and Ninja output. `Diagnostic`s can carry fixes (`FixIt`), which
  are offered only while the lines they were made for are unchanged.
- **Build Installer** is an `Action` too: build everything, collect files with the project's `install()` rules, run `winstaller`.

- **On a host**, the backend is `remote::RemoteCMakeBackend`: it pushes the project in `prepare()`, its `Runner` starts CMake through the agent, and
  `HostOutputParser` turns the host's file names into this computer's before `DiagnosticParser` sees them. `BuildController` swaps it in when the
  user picks the host, and keeps giving the explorer this computer's build folder (`localBuildDir()`).
- **The editors' flags on a host** come from `Backend::editing()`: a folder with a `compile_commands.json` that `remote::HostHeaders` made of the host's,
  naming copies of its headers. `BuildController::showHostEditing()` gives it to `cpptools::setProjectCompileDatabase(..., forHost)`, and
  `onCompileCommandsChanged` has the open files analyzed again. `CompileFlags::forHost` keeps this computer's include folders out of them.

## A folder on a host

The IDE works on a copy, so nothing else needs to know of hosts. `remote::HostCopy` (no UI, one worker thread) decides what goes which way: its records,
in `<copy>.host` beside the copy, have for each file the SHA-256, the host's stamp and the text that both sides last had. `sync()` compares everything,
`send()` only the files named, and `changed()` says without the host what waits. A file changed on both sides becomes a `Conflict` and is left alone until
`keepMine()` or `takeTheirs()`. `HostFolderController` runs it, fed by a watcher on the copy and by `onSaved`; its own writes come back through the
watcher and are found to be the same.

What changes on the host comes from the agent's `watch` job (`src/agent/watch.cpp`), through `remote::HostWatch`. inotify only says that something
happened; the agent then lists the files again and tells which ones differ from its last list, so git's rules hold and the order of events doesn't
matter. It watches folders that git doesn't ignore. Where the system can't tell, it lists every few seconds. `HostCopy::receive()` brings
just those files, by the same rules as `sync()` (both use `bring()`). The watch starts before the first list, so nothing falls between them. News of
our own writes is recognised by the stamp. Files with unsaved edits are given to `setBusy()`: they are postponed, not replaced, so the later save finds
the conflict and the merge editor opens instead of a "reload?" question.

It is built where it is: `RemoteCMakeBackend` with `Options::inPlace` has the folder itself as its source, and pushes nothing. `BuildController` is told
by `setFolder(folder, livesOn)` that only that host builds it; without the connection there is no backend (`waitsForHost()`). Before a run,
`onStarting` makes `HostFolderController::sendAll()` compare both sides; the build's thread waits at the `remote::SaveGate` until that is done, or
has failed. The gate is there so that the build's thread needs nothing of the controller, which may go first. `buildsThere()` is what keeps MCP
and scripts out, also while the host isn't connected.

git runs there too. `GitController::setHostFolder()` gives `git::Client` a `git::Runner`, `remote::HostGit`, which starts the host's git through the agent;
everything built on `query()` and `act()` works as it is. What differs is in `Client`: the repository's config is read by git itself (no Windows path in it can
lead to another computer), and the files in `.git` that say a merge is going on come through `stateFiles()`. `Repository::root` is the copy here,
`Repository::there` the places on the host. The agent's `gitwatch` job tells that something in `.git` changed.

An action first makes `HostFolderController::sendAll()` bring the saves there, and waits at the `SaveGate` on the actor's thread. Afterwards both sides are
compared again before its `done` is called, so that whoever asked finds the files as git left them. Staging skips the two full compares.

git and ssh ask by starting the agent's own program (`GIT_ASKPASS`, `SSH_ASKPASS`; `src/agent/ask.cpp`). It hands the question over a socket in a folder in
`~/.codetools/agent` that only the user can open, and only a program started by that command is listened to. The question comes here as a message, and
`Askpass::hostHooks()` shows it. `GitHostController` refuses for such a folder: Claude and scripts run nothing on a host.

That a folder is a host's copy is in the private state (`PrivateState::hostFolder`), never in the folder:
otherwise a cloned project could name a host's folder to write into.

## Running

`RunController` handles F5 and Ctrl+F5: build the target, then start it. `RunTarget` works out which program and with which settings,
without UI. A program run without the debugger is a `build::Process` whose output goes to Output's Program tab.

Debug > Profile is Ctrl+F5 with a program that waits before its first instruction. `RunController` says so (`onProgramSuspended`),
`ProfileController` starts a `ProfileRecorder`, and the program is resumed once `codetools_collector` says it is recording. The recorder waits
for that child process on a thread of its own. The collector writes the `.ctprofile` itself, and `ProfileStore` keeps it. It
opens as a tab: `ProfileEditor` around a `ProfileView`, whose `ProfileModel` reads the file and counts on a thread of its own (`profile/aggregate.h`). The
collector stops the program's threads for moments, so it is told "stop" or "drop" on its input and never killed unless it hangs; when the input ends, because the IDE
closes or crashes, it keeps nothing and leaves (`ProcessOptions::endsItself`). Claude and scripts start one through `ProfileController::startFor`, which never opens a dialog; every recording has an id, and its state is asked for
(`recordingOf`), so the wait stays off the UI thread. `ProfilingBuild` (no UI) says whether the build
is worth profiling and writes the profiling preset; it checks the result by loading the presets again and puts the file back if they don't work.

Run on Host builds the same way, then hands the program to `HostWorkController`: `remote::readProgram` checks it against the host, `remote::push`
sends it to a folder of its own, and it is started there: in a terminal (below), or by `remote::HostProcess` with its output in the same tab. The agent keeps a list of what it was sent
(hash, size, time) beside the work folder, which is how it tells a file changed on the host from one that is only old.

F5 and Ctrl+F5 start a program on the host when it was built there (`RunTarget`'s `makeHostPlan` keeps it inside the project's work folder, or the folder opened on the host) or is a
Linux program built here. For F5, `HostWorkController` asks the host what debuggers it has (`remote/debuggers.h`), makes a `dbg::DapSession` over the
agent, and hands it over with `onDebugReady`. `remote::DebugPlace` says what the debugger must know about the program: where its files are, and for a
bob program built here how its debug information spells the folder and where bob's script is ("bob programs under the debugger" in
`remote-host-plan.md`). While connected, `run.start`, `debug.continue` and `debug.restart` are host commands
(`Command::usesHost`): what they start is known only after the build, and a script or MCP may not start anything there.

**A program's terminal on a host.** `remote::HostTerminal` is one pseudo-terminal there with one program in it. Two sides hold it. The Terminal
panel's Program tab shows it: a `TerminalModel` shows any `TerminalSource`, and `HostTerminalSource` is the one over a `HostTerminal`. The other side
starts the program: `HostWorkController` for Ctrl+F5, `DapSession` for F5, through `dbg::ProgramTerminal`. lldb-dap asks for the program to be started
in the terminal (`runInTerminal`). gdb has no such request, so the agent opens a terminal without a program and gdb is told its name
(`set inferior-tty`). Whoever closes first ends the program, and `ended()` always comes, so the tab never waits for one that didn't start. Output that
the screen has no room for makes the program wait. Typed bytes go as hex in a message, not as data, so typing never waits for the host.
The Terminal and Debug panels share a dock: `programPaused()` puts Debug in front at a stop, and `programContinued()` the terminal again.

**A core dump on a host.** `remote::coresOn` (`remote/cores.h`) lists them with one shell script; a file counts by its ELF header, not its name.
`HostWorkController::pickCore` shows them in the quick pick and hands `LaunchOptions::core` to a `DapSession`, the same way as F5. The session shows one stop, at the
crash, and refuses to run on by itself, since lldb-dap 20 and gdb say yes to that. It sends no breakpoints. lldb-dap opens a core with `attach`; gdb has no request for
it, so it is loaded on its console (the table in `remote-host-plan.md` has the details).

Launch settings are saved in the project folder, so a cloned repository can supply them. They are used only when the user starts
something, and a program or working folder on another computer is refused before it is looked at.

## The debugger

```
DebugPanels, gutter marks   (UI)
        |
DebugController             polls the snapshot, holds the Locals and Watch trees (UI thread, no views)
        |
dbg::SwitchSession <------  dbg::DebugService   (debug_* commands for MCP and Python)
        |                   one dbg::IDebugSession at a time
dbg::DebugSession          Windows' debugger          dbg::DapSession     lldb-dap or gdb on a host
        |                                                     |
engine thread: dbgeng                                 worker thread: DAP over a dbg::DapPipe
```

`SwitchSession` stays in place while the debugger behind it changes, so nobody has to follow a new session. Only `launchOn()` (the user's F5 on a
host) leaves Windows' debugger; launch, attach and open dump go back to it. Source breakpoints and the exception policy go along. lldb's expressions
can call `system()`, so `DebugService` wants the full policy for them (`expressionsRunCode()`), and a breakpoint with a condition stays at home.

dbgeng wants all its calls on one thread and blocks while the program runs. `DebugSession` hides that: it owns the engine thread, and its
methods may be called from any other. Run-control calls return at once. `snapshot()` gives a versioned copy of the state, and
`waitForStop()` waits for one. `IDebugSession` (`include/dbg/isession.h`) is what the rest of the code knows; another debugger is another class behind
it.

`DapSession` is that class for debuggers that speak DAP, on a host (`remote::AgentPipe`) or here (`remote::LocalPipe`). What lldb and gdb do
differently stays inside it; the table is in [remote-host-plan.md](../remote-host-plan.md), "Where RH-4 stands". The debugger may be on another
computer, so what it says is not trusted: sizes are limited, and a source file on a network share is dropped.

- **Source breakpoints.** The session looks up the line's addresses in each module and sets an engine breakpoint at each, under one user
  breakpoint. Modules are looked at as they load, so a breakpoint in a DLL loaded later works.
- **Values** come from the engine's data model (`dx`), so Natvis applies. They cross as text.
- **Stepping** doesn't stop in code without source or in bob's runtime. Such frames are `external`, and shown as one row.
- **bob traps** and failed contracts stop at the bob line (`bobruntime.h`).
- **Symbols.** A PDB path recorded in a module is followed only if it is on a local drive.

The engine DLLs are copied from the Windows SDK's Debugging Tools; the copy in `System32` is older and lacks the data model.

`cppdebug_mcp.exe` serves the same `DebugService` over stdio without the IDE.

The engine can do more than the IDE shows. Conditions, hit counts, data breakpoints, memory, registers, threads, modules and
disassembly are reachable through MCP and Python only. See [debugger-plan.md](../debugger-plan.md).

## Git

The `git` library runs the user's own `git.exe`, so configuration, credentials, hooks and line endings behave as on the command line. It
reads git's machine formats and has no UI.

`git::Client` has two kinds of call, and the difference matters:

| Call | For | Runs |
|---|---|---|
| `query()` | What the IDE does on its own: status, diffs, blame | Without the programs a repository's config can name, and without the network |
| `act()` | What the user started: commit, pull, push | With the user's normal configuration and hooks |

A repository can name programs in its config (filters, for example). Those run in `query()` only after the user picks *Trust This Folder's
Git Settings*. If the configuration leads to another computer, git isn't run at all.

| Piece | Where |
|---|---|
| Status, branches, history | `status.h`, `repository.h`, `history.h` |
| Line changes and patches, for change bars and staging | `changes.h` |
| Pairing lines by what they say, for the diff tab | `alignment.h` |
| Conflict markers, three-way merge | `conflicts.h`, `merge.h` |
| git on a host | `git::Runner`, `remote/git.h` |
| Everything shown | `ide/git/`: `GitModel` holds the status, one controller per feature |

`GitController` reads the status again shortly after a save, a change on disk or under `.git`, and when the window comes to the front.
`codetools_askpass.exe` passes git's password questions to `GitCredentials`, which shows the prompt.
