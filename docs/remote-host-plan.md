# Remote host development: plan

*Drafted 2026-12-29 against commit 6513e49; revised the same day: a small agent on the host comes first, and LLDB is the preferred debugger. Feature 41 in `feature-roadmap.md`. Built so far: RH-0 to RH-5 ("Where RH-4 stands", "Editing Linux code on Windows").*

Goal: codetools on Windows pushes the open project to a Linux machine, builds it there with problems back in the editors, runs it, and debugs it with F5.

## Summary

- **The files stay on Windows; codetools pushes them.** Opening a folder that lives on the remote is a later, separate step (RH-6). The IDE has about 600 direct `std::filesystem` / `ifstream` uses in `ide/` and the editor controls, so remote folders would touch nearly everything.
- **One small program on the host, `codetools_agent`,** does the work there: files, processes, builds, starting the debugger. codetools starts it with `ssh host codetools_agent --stdio` and everything shares that one connection. No open port, certificate or login code of ours; the agent exits when the connection closes.
- **Debugging: LLDB first, GDB as the fallback.** The agent starts `lldb-dap` or `gdb -i dap` on the host and passes DAP (Debug Adapter Protocol) through. No LLDB build for Windows, no symbols copied back.
- **No new third-party libraries to link.**
- **First useful result: RH-0 to RH-3** (connect, agent, push, build). Debugging is RH-4.

```
 codetools (Windows)                              Linux host
 -------------------------------------------------------------------------
 HostConnection --- one ssh.exe / wsl.exe ------> codetools_agent --stdio
   channel: files      <------------------------>   ~/.codetools/work/<project>-<id>/
   channel: process    <------------------------>   cmake, ninja, gcc/clang, your program
   channel: debugger   <--------- DAP ---------->   lldb-dap  or  gdb -i dap
```

## Third-party software

| What | Where | Needed for | Notes |
|---|---|---|---|
| OpenSSH client (`ssh.exe`) | Windows (optional feature, usually installed) | All | Uses the user's `~/.ssh/config`, keys, agent and jump hosts |
| `wsl.exe` | Windows, optional | Development and tests | Second transport behind the same interface; test loop with no network |
| sshd, `sh` | Linux | All | Standard |
| CMake, Ninja, GCC or Clang | Linux | RH-3 | The agent reports what is missing |
| **`lldb-dap`, LLDB 20 or later** | Linux | RH-4 | Preferred. Distro package, or our pinned LLVM 23.1.2 |
| GDB 14 or later, with Python | Linux | RH-4 | Fallback when there is no usable `lldb-dap` |
| json5 (have it) | Linked, both sides | Message headers, DAP | Header-only, std-only |
| libclang 23.1.2 (have it) | Linked, Windows | RH-5 | Parses with a Linux target triple |
| A C++ compiler and CMake in WSL | Build time only | The agent | One static binary runs on any distro; one build each for x86_64 and arm64 |

**Looked at and not chosen**

| Option | Why not |
|---|---|
| A web server on the host, over WSS | Adds certificates, sign-in, an open port and keeping a server running. ssh covers all of that, and is needed anyway to install the agent. Reconsider for a browser client, shared hosts, or machines without ssh; the message format does not depend on the transport, so it can be added then |
| The host connecting back to Windows | Only helps when Windows can't reach the host; otherwise it moves the open port to the PC |
| Protobuf / gRPC | A dependency and a code generation step for one private pipe. A JSON header plus raw bytes carries file data as well |
| Linking LLDB into the agent | Large, with its own dependencies; ends the single static binary. GDB can't be linked at all, so a child process is needed anyway |
| LLDB on Windows as the client, to `lldb-server` on the host | LLDB itself is fine; this split is the problem. Needs LLDB in our Windows LLVM build, forwarded ports, and the target's libraries and symbols on Windows |
| dbgeng to `gdbserver` | WinDbg supports it, but our code is tied to CodeView and Windows exceptions, and Microsoft documents a `gdbserver` thread-event crash |
| libssh2, libssh | We would own host keys, agents, `ssh_config`, jump hosts and security updates |
| rsync, Mutagen | rsync isn't on Windows; Mutagen is another program to install, with two-way conflicts we don't need |
| google/cppdap | Workable, but brings its own JSON layer and threads. Fallback if our own DAP client proves troublesome |

## What the code already gives us

| Existing piece | Use |
|---|---|
| `build::Process`: raw bytes, stdin, kill | Runs the one `ssh.exe` |
| `build::BobServer` (`bobc --serve`, JSON lines over a pipe) | The same shape as the agent's client: a helper process, requests, answers, restarts |
| `DiagnosticParser` reads GCC/Clang output | Needs only path mapping |
| `codetools_askpass` and `ide/Askpass` (sets `SSH_ASKPASS`) | Passphrase and host-key questions, for git and hosts (shared since RH-0) |
| Custom terminal profiles | A remote shell works today: `Dev box = ssh -t me@devbox` in `CodeTools.terminal.profiles` |
| `setProjectCompileDatabase()` | Points the editor at a translated `compile_commands.json` |
| Panels read `dbg::Snapshot`, `StackFrame`, `Variable` | The debugger UI can stay the same over another session type |

**What assumes Windows today**

- `BuildSession` runs each step in its own `build::Process`, on this computer. It needs an interface for "run this and give me its output", with a local and a remote version.
- `presets.cpp` expands `${hostSystemName}` to `"Windows"`. Presets for a remote need `"Linux"`, or their `condition`s give the wrong list.
- `std::filesystem::path` on Windows does not treat `/home/me/a.cpp` as absolute, so `DiagnosticParser::resolve` and `absolutize` in `compileflags.cpp` would mangle remote paths.
- `DebugController` and `DebugService` held a concrete `DebugSession` (fixed 2026-12-30: `dbg::IDebugSession`).
- `src/build/process.cpp` is Win32 only. The agent needs the POSIX version, which feature 36 (step 2) plans too: write it once.

## Spike: DAP over stdin/stdout (2026-12-29)

A small client drove the debuggers on Linux through pipes only. ssh carries the same pipes, but **ssh itself was not in the test**, and neither were Windows or LLDB 23.

| | lldb-dap 20 | lldb-dap 18 | gdb 15.1 |
|---|---|---|---|
| Launch, conditional breakpoint, step, stack, locals, expand a `std::vector`, evaluate, disassemble | Yes | Yes | Yes |
| Program output, exit code | Yes | Yes | Yes |
| Read memory | Yes | Not offered; **sending it anyway ended the adapter** | Yes |
| Data breakpoint through DAP | Offered (request not tried) | Not offered | Not offered |
| Watchpoint through the debugger console (`evaluate`, context `repl`) | Yes | Yes | Yes |

So LLDB 20 is the minimum for the preferred path. Check the advertised capabilities before every optional request, and set data breakpoints through the console when DAP has none. Rerun this with our 23.1.2 in RH-4.

## Design

### Connection (`HostConnection`)

- Two implementations, `SshHost` and `WslHost`: each only gives the local command line that starts a command on the host.
- Used for two things: a plain-shell probe (`uname -sm`, home folder, is our agent there), and running the agent. All else goes through the agent.
- ssh joins its arguments into one string for the login shell. Send `sh -c '<script>'` with one POSIX quoting function, tested hard. Reject host names starting with `-`.
- OpenSSH on Windows has no connection sharing (ControlMaster), so every separate command would be a new handshake. One long-lived connection avoids that.

**As built (RH-0, 2026-12-29).** The library is `remote` (`include/remote/`, `src/remote/`), the UI is `ide/remote/HostsController`, and
ssh's questions go through `ide/Askpass`, which git uses too.

- Hosts: the setting `CodeTools.remote.hosts` (Options > Remote Hosts), such as `Dev box = ssh me@devbox; Ubuntu = wsl Ubuntu`. An address that
  could be an option or a command (`-oProxyCommand=...`, `&`, `$(...)`) is refused.
- Tools > Connect to Host, Open Terminal on Host and Disconnect from Host; the hosts are also in the Terminal panel's + menu. All three commands are
  the user's only: not for MCP, Claude or scripts. Opening a project connects to nothing.
- ssh always gets `StrictHostKeyChecking=ask` and `ClearAllForwardings=yes`, over what the user's ssh config says. When nothing can show a
  question it also gets `BatchMode=yes`: without it ssh waits for an answer on a console nobody sees, for ever (a test found that).
- Tests: `remote_tests` against WSL, and over ssh to an sshd in WSL reached through a pipe, with keys made for each test
  (`unittests/wslssh.h`; `unittests/fixtures/remote/get_sshd.sh` gets the sshd, unpacked and not installed). 30 hard arguments arrive unchanged.

### Agent (`codetools_agent`)

- C++17, std + POSIX + json5. A new target in this repo; shares `include/remote/` (messages, framing) with the IDE.
- **Install:** codetools ships the Linux binaries, sends the right one through ssh to `~/.codetools/agent/<version>/`, and checks its hash. No download by the host, no root. For another CPU type: build it on the host from source.
- **Version:** the first message carries it; a mismatch means install the matching one. No compatibility between versions to maintain.
- **Framing:** header length, payload length, a JSON header, raw bytes. A fixed marker comes first, because login scripts can print text before the agent starts.
- **Channels:** each file transfer, process and debugger has its own number. Send in small pieces with a limit per channel, so a large push does not hold up debugger stepping.
- **Operations, first version:** host info and tools found; file hashes for a folder; write, delete and read files; start a process (arguments, folder, environment), its input, output, signal and exit code. Later: file watching, a terminal.
- **Processes** each run in their own process group, so Cancel ends the whole tree. When the connection closes, the agent ends everything it started, then itself.

**As built (RH-1, 2026-12-30).** The host's side is `src/agent`, codetools' side `remote::Agent`, the messages `remote::Link` (both sides use it).

- One connection does it all: the shell script says what the host is, says whether the agent is there, takes it when it isn't, and becomes it. So a
  passphrase is asked once. The agent's folder is `~/.codetools/agent/<hash of the program>/`, so there is no version to compare; old ones stay.
- **Asks first:** the first connection of a folder to a host asks, and so does putting the program there. The folder's hosts are in its private
  state, not in the project. Opening another folder disconnects.
- Messages: 32 KB of data at most in one, 512 KB under way per channel, channels in turn. Damaged or oversized messages end the connection.
- Jobs: `process` (arguments, folder, environment, input, both outputs as bytes, exit code, cancel) and `tools`. File jobs come with RH-2.
- `build::Process` for Linux and macOS is `src/build/process_posix.cpp`, for feature 36 too. A run's processes are ended by their group and, on Linux,
  by a variable that all of them carry, so one that left the group ends as well. The agent also adopts orphans, collects the ended ones, and ends
  the rest when it goes. On a Mac each run has a session of its
  own, and all in it end (ninja gives each command its own group, so the group wasn't enough); only something that begins another session would stay.
- The agent ends when its input does, on a signal, or after 5 minutes without a word (codetools says one every 30 seconds).
- Tools are looked for with the PATH of the user's login shell, which plain ssh doesn't give. The folders of `remote.toolFolders` (2027-01-02, by
  host, only in the user's settings) go before it, for everything the agent finds and runs: `remote::toolFolders`, the agent's "path" message.
- The program is read with `dd`, never more than what is left: macOS's `head -c` also takes what comes behind it (measured 2027-01-02, macOS 26.7).
- **Building it:** `cmake/agent.cmake` builds it with the C++ compiler and CMake in WSL, static, into `<build folder>/agents`, and the installer ships
  that folder. Only Linux x86_64 so far. The static program uses the distribution's glibc, not musl. For arm64 or a Mac: run `src/agent/build.sh`
  there and put the result in the same folder. Without WSL the IDE builds, and says it has no helper program when a host needs one.
- Tests: `agent_tests` on Linux (16: the POSIX `Process`, the messages), `remote_tests` from Windows against WSL, directly and over ssh.

### Paths

- `RemotePath` is a string-based POSIX path type, not `std::filesystem::path`. `PathMap` converts both ways for one project and host: source folder, build folder, header cache.

### Push (`RemoteSync`)

1. File list: `git ls-files --stage` and `--others --exclude-standard` through `git::Client::query()`; without git, a folder walk with default excludes. `.git` and build folders are never sent.
2. The agent returns the hashes of what the host has (cached by size and time); codetools sends only what differs. Each file is written to a temporary name, then renamed.
3. Delete on the host only files that *we* pushed earlier and that are gone locally. Never clear a folder we did not create.
   A file that changed on the host since we sent it is neither overwritten nor deleted: the push stops before changing anything and lists them.
4. Runs before each remote build, after unsaved files are saved. Also a command: **Push to Host**.

Details that will bite otherwise:

- **Timestamps:** use the host's clock for written files. Otherwise clock differences make Ninja skip or repeat work.
- **Executable bits:** Windows has none. Take them from the git index (`100755`), or scripts won't run.
- **Line endings:** with `core.autocrlf`, a `#!/bin/sh` script arrives with CRLF and fails. Warn and suggest `.gitattributes`; do not rewrite silently.
- **Two PCs, one host:** the desktop and the laptop must not overwrite each other, so the folder name carries a per-machine id.
- **Names that differ only in case** are legal on Linux and not on Windows: report them.

**As built (RH-2, 2026-12-30):**

- `include/remote/push.h` (which files, and sending them), `work.h` (names, checked on both sides), `elf.h` (what a program needs), `process.h`
  (`HostProcess`, `PathMap`); `src/agent/push.cpp`; `ide/remote/HostWorkController`.
- One agent job, `push`: codetools sends the whole list (path, hash, size, executable), the agent answers what it wants, what it will delete and what is
  in conflict, and then gets the files. Any conflict ends it with nothing changed.
- The work folder is `~/.codetools/work/<project>-<id>/`: `src` is the project, `run/<target>` a program built here. The id is random, made once
  per folder and computer, in the folder's private state.
- What was sent is written down file by file (`sent-src`, `sent-run+<target>`), so a push that was cut off is finished by the next one. A second push
  to the same folder at the same time is refused.
- The agent opens each folder without following links, so a link on the host can't lead a write or a delete out of the work folder.
- A file that is the same on both sides is no conflict, whoever wrote it. Files the host made itself (a build, a program's output) are left alone. A
  program that changes a file it was sent with does cause a conflict on its next run.
- bob: `system: "linux"` on a target in `bob.json5` (`docs/ide-bob-plan.md`, section 2).
- Not sent: links, submodules. Said, not changed: `#!` scripts with Windows line ends.

### Build (`RemoteCMakeBackend`)

- Same presets, picker and Build commands. The picker gets a host next to the preset; "This computer" is the default.
- `build::Runner`: a small interface for what `BuildSession::step` does with `Process` (start, output lines, kill, wait). The local one wraps `Process`; the remote one is an agent process channel. Cancel then works the same way in both.
- Remote runs start from the host's environment, never from this computer's.
- Configure writes the CMake File API query on the host, then fetches the reply and `compile_commands.json` into `.codetools/remote/<host>/`. Targets come from `cmakemodel` as now.
- A parser wrapper maps host paths to local ones before `DiagnosticParser`, so problems, squiggles and Ctrl+click in Output work. A file with no local copy (a system header) opens read-only, fetched on demand.

**As built (RH-3, 2026-12-30):**

- `build::Runner` is in `include/build/process.h`; `Backend` says which one runs its commands, which host it builds on, and ends what it waits for.
  `remote::RemoteCMakeBackend` (`include/remote/cmakebackend.h`) is the backend; `ide/remote/HostWorkController` makes it.
- **The choice is a toolbar of its own, "Build Host",** shown while a host is connected and the folder is a CMake project: "This computer", or the
  host. Only the user picks it. Each computer keeps its own preset. Disconnecting, or opening a folder, goes back to this computer.
- **Presets are read as CMake has them there:** `${hostSystemName}` is the host's, `${sourceDir}` its copy of the project, `$env{HOME}` its home. A
  preset whose `binaryDir` is outside the project's work folder is refused before anything is sent. `$env{}` of another variable isn't known here.
- Every run pushes first; files changed there stop it. Nothing is configured again when the host has CMake's cache, its reply and, where the preset
  asks for them, the compile commands. Built-in presets use Make when the host has no Ninja. Builds use all the host's processors.
- **What comes back** is in `.codetools/remote/<host>/<preset>/`: CMake's reply, with the project's folder replaced by the one here, and the compile
  commands as they are there (`compile_commands.host.json`). RH-5 makes the editors' of them. The explorer keeps this computer's preset.
- A problem in one of the host's own headers opens a read-only copy, `.codetools/remote/<host>/files/<path>`, fetched when a step ends (30 files of
  4 MB at most). A name that Windows can't have, or would read as something else, gets no copy.
- ld's `undefined reference` and `multiple definition` are problems too, without a line.
- **An untracked folder that CMake built in is never sent,** ignored by git or not: this computer's cache would break the build there.
- **Claude, MCP and scripts can't start a build while the host is chosen,** stricter than "Security" allows: a build runs whatever the project's files
  say. They can read its state, output and problems, and cancel it. The other host commands are now refused for scripts as well, as RH-0 says.
- Not yet: starting what was built there (RH-4), Build Installer for a host, a build that goes on without the connection.

### Programs built on Windows (bob)

`bobc --target=linux` makes Linux programs on Windows, so for bob the host needs no compiler:

- **RH-2, push and run:** build here, send the program and the data files the user names, set the executable bit, run it through the agent with its
  output in the IDE, and end it with Stop. It is for any Linux program built here, not only bob's. The agent reports the host's libc version, and a
  program that needs a newer one is refused before it is sent (bob needs glibc 2.34).
- **RH-3, build on the host:** C++ first. bob joins when `bobc` runs on Linux.
- **RH-4, debug:** the debugger starts the pushed program, and the source paths in its debug information are Windows paths: see "bob programs
  under the debugger" below.

bob's Linux port is moving fast (2026-12-29: almost complete, says the user): read its `docs/porting.md`, "Linux port status", again at the start of
RH-2, RH-3 and RH-4.

### Run and debug

- Pull an interface, `dbg::IDebugSession`, out of `DebugSession`'s public methods. The dbgeng class implements it unchanged. `DebugController` and `DebugService` take the interface. Do this first and on its own; the existing tests cover it.
  **Done 2026-12-30:** `include/dbg/isession.h`. `DebugController` owns whichever session it is given (Windows' own by default); a test runs it and
  `DebugService` over a debugger that isn't Windows'.
- `dbg::DapSession` implements it over a DAP client: launch, attach, breakpoints with conditions and hit counts, stepping, stack, locals, evaluate, memory, disassembly, threads, modules. Its pipe is an agent channel, or a local process.
- **Which debugger:** `lldb-dap` 20 or later (also found as `lldb-dap-20` and so on), else GDB 14 or later, else say what to install. The user can choose per host. An older `lldb-dap` is used only when picked by hand.
- **Why LLDB first:** its expressions are evaluated by Clang, it can match our LLVM version, and it is the native debugger on macOS. GDB stays because many Linux machines have only that, and because GCC ships GDB printers for its own standard library.
- **If DAP is too narrow** for something, use the debugger's console first. After that, a separate helper on the host built on LLDB's C++ API, not a change to the agent.
- `LaunchOptions` gains the host and a `RemotePath` program; `SymbolPath` stays Windows-only. Remote launch settings also need environment variables (`DISPLAY`, `WAYLAND_DISPLAY` for GUI programs).
- Exceptions: Windows codes don't apply. `ExceptionPolicy::breakOnCpp` maps to DAP's exception filters; signals show their name in `StopInfo::text`.
- **Program input:** first version shows output only. Interactive programs come next, through DAP's `runInTerminal` and a terminal tab. **Done 2026-12-30**, below.
- **Attach** may be refused by `kernel.yama.ptrace_scope`. Explain it in the error; do not change the host's setting.

`DapSession` serves the local Linux and macOS ports (feature 36) too, with the adapter as a local process: one backend instead of two.

### Where RH-4 stands (2026-12-30)

Done: the interface (69b8514), `dbg::DapSession` (116f366), and **F5 / Ctrl+F5 on the host** in the IDE. Then **program input** and **core dumps**, which ends RH-4.

- **F5 on the host.** `LaunchOptions::host`, `dbg::SwitchSession`, `remote/debuggers.h` and `HostWorkController::onDebugReady`: how they fit together is
  in `design/build-debug-git.md`. Tested in WSL (unit tests, and a GUI test with gdb) with gdb 15.1 and lldb-dap 20.1.2: a project built there stops on the line of the file here.
- **The panels wait for the host.** Locals and watches are read on the UI thread at each stop, as for Windows' debugger. Each answer may take up to
  10 s when the debugger hangs, and the window waits with it. Not measured over a slow network.
- **The pieces.** `DapReader` splits the messages (32 MB each at most, 64 levels). `DapPipe` is the debugger's input and output: `remote::AgentPipe`
  on a host, `remote::LocalPipe` on this computer. `DapSession` has one worker thread, as `DebugSession` has. `terminate()` doesn't wait for a
  debugger that hangs.
- **Program input.** A program on the host runs in the Terminal panel's Program tab, with and without the debugger; the setting
  `CodeTools.remote.programsInTerminal` (on) goes back to output only. How it fits together is in `design/build-debug-git.md`. gdb's DAP has no
  `runInTerminal` (15.1), so gdb gets the name of a terminal that the agent opened. Tested in WSL with gdb 15.1, lldb-dap 20.1.2 and 23.1.8: typing,
  the size, Ctrl+C (the program stops in the debugger), Stop, and closing the tab.
- **Core dumps.** Debug > Open Core Dump on Host. Tested with cores made by gdb, one thread and several, in gdb 15.1, lldb-dap 20.1.2 and
  23.1.8. Not tried: Ubuntu's apport and systemd-coredump on a real machine (their folders are looked in, and compressed ones only named), a core from another computer
  than the one its program and libraries are on.
- **Not in it:** execute data breakpoints, bob's traps. A program it launched can't be detached: the agent ends
  what the debugger started.
- **Tests.** Eleven scenarios (`unittests/dapscenarios.h`) run against lldb-dap 20.1.2, lldb-dap 23.1.8 and gdb 15.1 in WSL, through the agent
  (`remote_tests`), and against recordings of those runs (`cppdebug_tests`, no WSL needed). How to record: `unittests/fixtures/dap/README.md`.
  Not tried: gdb 14 or 16 and later, our own LLVM 23.1.2 build on Linux, arm64, macOS, a real network.

What the debuggers do differently (spike rerun 2026-12-30), all handled inside `DapSession`:

| | lldb-dap 20 | lldb-dap 23 | gdb 15.1 |
|---|---|---|---|
| First stop | The loader, said to be SIGSTOP | The loader, "entry" | `main`, by a breakpoint of its own |
| `launch` | Answered at once | Answered after `configurationDone` | Starts the program before `configurationDone`, so breakpoints go first |
| Program missing, or a space in its name | Handled | Handled | Says yes, and nothing happens: the program is loaded with `file "..."` on the console first |
| Attach refused by the system | Explains `ptrace_scope` | Explains `ptrace_scope` | Says yes, without threads |
| Changing breakpoints while the program runs | Yes | Yes | Refused: it is stopped for a moment. During a step the change waits for its end |
| `hitCondition` "3" | Third hit | Third hit | Fourth hit |
| Break on throw | `cpp_throw` | `cpp_throw` | Its filter works but reports failure and can't be removed: `catch throw` on the console |
| The program's terminal | `runInTerminal`; refused, it waits 20 s, so the session ends it | The same | None: `set inferior-tty` on the console |
| A core dump | `attach` with `coreFile`; finds the program itself. Says yes to `continue` | The same; refuses `continue`. Several threads: a stop for each, `preserveFocusHint` on all but the crashed one | No request: `core-file` on the console, with two of its Python listeners taken off first, or it thinks the core runs. The program comes from `info auxv` and `info proc mappings` |
| Data breakpoints | Yes, by an id of its own form | Yes | `watch -l` on the console |
| Ended by a signal | Exit code is the signal | Exit code is the signal | Exit code 0; `$_exitsignal` has it |
| Threads | System ids | System ids; may miss a new one, its console doesn't | 1, 2, ...; system ids on the console |

A program ended by a signal has the exit code 128 + signal, as in a shell.

**Expressions on lldb** (decided 2026-12-30): `evaluate` on lldb calls functions of the program, so
`system("...")` runs a command on the host. That is as much as the console can do, so `debug_evaluate`, `debug_children` and breakpoint conditions need
the full level there (`IDebugSession::expressionsRunCode()`). A conditional breakpoint set earlier is left out on the host, because Claude may have set
it. gdb is told not to call functions (`may-call-functions off`), and `$_shell` is refused, so nothing changes there.

**bob programs under the debugger** (2027-01-02; needs a bob with `-g` for Linux, tried with its `linux-debug` branch):

- **Is it a bob program?** `bobc -g` puts bob's own script, `bobDebug.py`, into the program for gdb (section `.debug_gdb_scripts`, entry
  `gdb.inlined-script.bobDebug`). `readProgram()` looks for that, so no name or setting is involved, and the script always fits the program.
- **lldb-dap** gets that same text as `debug/bob/bobDebug.py` in the project's work folder, and `command script import` in `initCommands`.
- **gdb** gets `add-auto-load-safe-path <the project's work folder>`, and no other folder, and then runs the script in the program itself.
- **Source names.** Breakpoints are set by the names bobc recorded (`D:/code/app/main.bob`), so they work without the sources there. The debuggers
  compare capitals, so the project's folder is spelled as it is in the program (`recordedFolder()`). `substitute-path` and `target.source-map` lead to
  the pushed copy, for the debuggers' own `list`. A stop's file may come back as either name, and is the file here.
- **gdb on Linux takes `D:/...` for a name without a folder.** It puts one before it, or finds a file of the same name in the current folder. So
  `DapSession` asks it for the recorded names of the stack's files (`Options::bob`).
- **gdb and bob's values.** Its DAP leaves out a string's quotes and gives an object as `Animal @ 0x...` with nothing inside; `DapSession` adds both.
  A bob program has no `main` for gdb to stop at first: `tbreak bobMain`.
- **Not in it:** a core dump with lldb doesn't get the script, as the program isn't known here then. bob's traps are shown as the signal they end with.
- **Tests:** `unittests/test_remote_bob_debug.cpp`, in WSL with gdb 15.1, lldb-dap 20.1.2 and 23.1.8. `CPPCODETOOLS_BOB_LINUX_ROOT` names the bob
  checkout for them (default: `CPPCODETOOLS_BOB_ROOT`); without `-g` for Linux there they are skipped.

The debugger GUI tests ran on 2026-12-30 after the interface change: all 13 passed.
Remote hosts so far were
tried only against WSL and a test sshd in it: not over a real network, on arm64 or on a Mac. No automated test checks that scripts are refused
host commands.

### Editing Linux code on Windows (RH-5)

Without this, a file that includes `<unistd.h>` shows false errors, and `#ifdef __linux__` code is faded.

- Ask the host's compiler for its include folders and target (`g++ -E -v`), and copy those folders once into a local header cache, links resolved.
- Write a translated `compile_commands.json`: host paths mapped to the project and the cache, `--target=<host triple>` added, GCC-only flags dropped. Hand it to `setProjectCompileDatabase()`.
- The cache is on a local drive, so the `LocalFiles` protection keeps working.
- Known gap: a few Linux kernel headers differ only in case.

**As built (2026-12-31):** `remote::HostHeaders` (`include/remote/headers.h`), run by `RemoteCMakeBackend` on a thread of its own after each run on
the host, and when the host or a preset is picked. A build never waits for it.

- **When:** the editors change over once the project has been configured on the host, and go back when "This computer" is picked or the connection
  ends. The last copy is used at once after connecting again, then checked.
- **clang's own headers ship with the IDE** (`clang/include` beside the exe, 9 MB). A first try with gcc's `immintrin.h` and the like gave 2,693
  errors in one POSIX file, with clang's none. gcc's come last, for `omp.h`.
- **What is copied:** every folder the host's compilers search, each other folder the build names (`-I/opt/x/include`), and the headers the build makes
  (`.codetools/remote/<host>/<preset>/generated`). Files over 4 MB and folders like `/usr` itself are left out. A folder is copied again only when a
  name, size or time in it changed (0.04 s to find out).
- **Measured with WSL:** 5,340 files, 90 MB, 4 to 6 s the first time. They are kept per project and host, since nothing may be written elsewhere.
- **Flags:** only the ones known to matter for reading code are kept, so the host can't put one on libclang's command line. `-Werror` goes, as clang
  warns of other things than gcc; so does `-march=native`, which would mean this computer's processor. Without `-std=`, the compiler's default is asked.
- C files are read as C (this computer's own flags still read them as C++). The include folders of Options and of this computer's targets are left out.
- A link inside `.codetools` that leads elsewhere stops the copy; fetching a header a problem is in checks that now too.
- An arm64 host needs `arm_neon.h` and the like, which LLVM makes only when it is built for that processor too (ours is x86 only).
- **Not yet:** Mac hosts, the explorer's targets from the host, stepping into a copied header while debugging. The symbol index is not made again
  for the host. A project file whose name differs from a system header only in capitals (`String.h`) hides it, as in builds on Windows.

### Opening a folder on the host (RH-6)

*Designed and approved 2026-12-31. Built: the agent's part (RH-6a), opening, saving and merging in the IDE (RH-6b), changes made on the host (RH-6c), building and debugging there (RH-6d), and git there (RH-6e).*

**Goal:** open `/home/me/project` on a connected host and work in it as in a folder here: edit, save, search, navigate, git, build, F5.

**A synced copy here.** The host's folder is the real one. The IDE works on a copy of its source files, and every save goes back.

| | Synced copy | No copy, all remote |
|---|---|---|
| Change to the IDE | New code in `remote`, the agent and a few controllers | About 1,000 lines in 150 files of `ide/` and `NativeEditControls` use files directly |
| Editors, index, search, class view, Designer | As today, at local speed | Each has to work with paths that aren't Windows' and files that arrive late |
| libclang | Reads the copy, with RH-5's headers | Still needs local files or a virtual file system |
| Connection lost | Keep editing; saves wait | Nothing works |
| Price | Disk space, a first copy, two places to keep in step | A round trip for every file (0.5 ms at best, a real network 10 to 100 times that) |

A third way, running the index and clangd on the host, needs LLVM in the agent for every CPU. The agent is meant to stay small.

**Opening**

- **File > Open Folder on Host...** lists folders through the agent. Only the user can open one: not Claude, MCP, scripts, or anything in a project.
- The first time, a question names the folder and says that codetools will save into it. The answer is kept in the user's settings, per host and folder.
- Refused: `/`, the home folder itself, system folders, and `~/.codetools`.
- The copy goes to `%LOCALAPPDATA%\codetools\hosts\<host>\<project>-<id>`; an option names another place. It opens as a normal folder with
  a mark: the title and status bar show `project [Here]`.

**The copy**

- **What is copied:** what `git ls-files` lists, plus untracked files that aren't ignored. Without git: RH-2's walk with its excludes. Build output, `.git`,
  links and files over 10 MB aren't. The explorer shows that something was left out.
- First copy with `tar`, as RH-5 does. Measured in WSL for 5,000 files (40 MB): listing 0.01 s, hashing 0.16 s, packing 0.1 s. Writing them here
  took RH-5 4 to 6 s for as many. Above 50,000 files or 1 GB it asks before going on.
- A manifest keeps, for each file, the hash both sides last had in common. Everything below is decided by it.
- Names that Windows can't have (devices too, with `COM` and a superscript digit, `CONIN$`), or files and folders that differ only in capitals by NTFS's
  rules, are listed and not copied (`src/remote/hostfiles.cpp`).

**Saving**

1. The editor saves the copy, as today, then sends the file with the hash the host's was last known to have.
2. The agent compares. The same: it writes. Different: it writes nothing, and the IDE opens the merge editor (host's, yours, last common).
3. The tab shows that a save is on its way, waiting for a connection, or refused. Closing the IDE with saves waiting asks.

Every change to the copy goes this way, whoever made it: a rename over many files, Claude's edits, Replace in Files, new and deleted files. A
watcher on the copy finds them, so no controller needs to know of hosts. More than 20 deletions at once are asked about first.

**Changes on the host** (a `git pull` in a terminal, a generator): the agent watches with inotify and sends names in batches; the file is fetched, and an
open tab reloads as for a change here. Watches are limited (524,288 and 128 instances in WSL). When they run out, and after each reconnect, a compare by
size and time does it instead. A file changed on both sides is never overwritten on either.

**Git runs on the host.** `git::Client` starts a program in one place (`Client::run`), so it gets a runner, as builds have `build::Runner`. The rules for
`query()` stay (no programs that the repository's config names). Work to do: `Repository` holds Windows paths, `findRepository` and
the config reader read `.git` directly, `GitController` watches it, and passwords need askpass on the host. The user's keys here aren't sent there.

**Build, run, debug:** as RH-3 and RH-4, in the folder itself. There is no push and no `~/.codetools/work`; saves that wait go first. "This computer" isn't
offered as a build host.

**Search:** in the copy, as today. Ignored files and build output aren't found; `grep` on the host can come later.

**Writing safely on the host** (agreed 2026-12-31: codetools may write in a folder the user opened and confirmed)

- The agent opens each part of a path without following links, as push does. A link in the project is shown, not followed or replaced.
- Each write names the hash it replaces. The new text goes to a temporary file beside the old one, which takes its place with the same mode.
  Another program that writes in the same instant can still lose; the gap is between compare and rename.
- A file with several names (hard links), or with another owner, is written in place, as a rename would break it.
- Deleting needs the hash too. Nothing is deleted because it is missing here, unless the manifest says that it was copied.
- The host isn't trusted either: names, sizes and counts are checked, and nothing is written outside the copy.

**Steps**

| Step | Content | Size | Done when |
|---|---|---|---|
| RH-6a Agent | List, read, compare-and-write, delete, rename; its own tests | Medium | A stale hash, a link out of the folder and a full disk change nothing |
| RH-6b Open and save | Folder picker, question, first copy, manifest, saves, conflicts | Large | Edit, save, and the file on the host has it; a file changed there opens the merge editor |
| RH-6c Changes from the host | inotify, compare, reconnect, waiting saves | Medium | `git checkout` in a terminal there updates explorer and tabs; edits made without a connection arrive after it |
| RH-6d Build and debug in place | RH-3 and RH-4 without a push | Small | F5 stops in a program of a host folder |
| RH-6e Git on the host | A runner for `git::Client`, paths, `.git` watch, askpass | Medium-large | Changes, commit, history and a push with a passphrase work on a host folder |

6a to 6c are useful together, and each later step by itself. All is tested against WSL first. For a folder inside WSL, `\\wsl.localhost` isn't a way
around this: codetools treats network paths as untrusted, and git and file watching are slow or missing there.

**Decided 2026-12-31:** the synced copy; sent on every save, since builds and terminals there expect it; limits of 10 MB per file, 50,000 files, 1 GB
and 20 deletions; 6a to 6d first, git on the host (6e) after them.

**As built (RH-6a, 2026-12-31):**

- On the host: `src/agent/files.cpp` (`ProjectFolder`: what is done to files) and `folder.cpp` (the jobs `folder` and `browse`). Here:
  `remote::HostFolder` and `browse()` (`include/remote/folder.h`), blocking, for a worker thread. Shared rules and formats: `remote/work.h`.
- `folder` stays open and takes one request after the other: list, read many, write, delete, rename, remove an empty folder. The answer to a conflict
  has the hash of what is there now. Asking again after a lost answer is safe: what is already as wanted counts as done.
- The list has a stamp per file (times, inode, size), so a later list shows what changed without reading it. Links and submodules are listed as such.
- The folder is opened by its real path only. When there is a link in it, the agent says where it leads, and that is what the user must be asked about.
  Also refused: `~/.ssh`, `~/.gnupg`, a folder with the home folder in it, and anything inside a `.git`.
- `.git` and `.codetools` are never listed, read or written, at any depth.
- A write goes over the file itself, not beside it, also when it has extended attributes or ACLs, or when the folder can't be written. Growth is
  written first, and the old content is put back if it fails. A read-only file is refused.
- A new file, or a new name, never replaces one that appears at the last moment. For a changed file a small gap is left, as designed.
- Listing with git switches off `core.fsmonitor`, which names a program.
- Tests: `agent_tests` on Linux (a stale hash, links, a real full disk of 64 KB), `remote_tests` through WSL.
- **Measured** (WSL, Debug build): 5,000 files with 41 MB read in 1.8 s; a save takes 0.9 ms. It was 16 ms until `build::Process` waited for
  output instead of looking every 15 ms; that helps each message to a host, debugging too.
- **Not tested:** a Mac (its calls are written, never compiled), a network file system, a file with another owner.

**As built (RH-6b, 2026-12-31):**

- `remote::HostCopy` (`include/remote/copy.h`) has the rules and the manifest, without UI. `HostFolderController` and `HostConflictController`
  (`ide/remote/`) are the IDE's part. How they work together: `design/build-debug-git.md`, "A folder on a host".
- **The first copy comes through the agent's `read`**, not `tar`: it checks each file's hash. Measured (WSL, Debug build,
  5,000 files with 54 MB): first copy 6.5 s, most of it writing the files here; comparing when nothing changed 0.23 s; one save 1 ms.
- The folder opens once its copy is complete. If that fails, the folder that was open stays open.
- A new file is sent only if git doesn't ignore it there (a new request, `ignored`), and never from a folder with a `CMakeCache.txt`.
- A file renamed here is renamed there, so it keeps its mode.
- Deleting asks above 20 files, and also when nothing at all is left. If the copy itself is gone, nothing is deleted there.
- **Different from the design:** what was left out is listed in Output, not shown in the explorer. Changes on the host come when connecting or opening, as
  the watcher there is RH-6c. The build still pushes to its own work folder (RH-6d).
- **With changes waiting,** closing the window asks; opening another folder only says so in Output. They are kept in the copy either way.

**As built (RH-6c, 2026-12-31):**

- On the host: `src/agent/watch.cpp`, the job `watch`. Here: `remote::HostWatch` and `HostCopy::receive()`. How they work together:
  `design/build-debug-git.md`, "A folder on a host".
- **Different from the design:** events aren't turned into names. They only start a new list, which is compared with the last one. That keeps git's
  rules, renamed folders and lost events right, and the list is cheap. After a list it waits ten times as long as that took, so a build that writes
  into the project doesn't keep it busy.
- When there are no watches left, the agent itself lists every 3 seconds or more, not the IDE. The same goes for network drives, `/mnt/c` in WSL, and
  Macs, whose own way (FSEvents) isn't used yet.
- A failed list says nothing is gone. A file that is no longer listed is looked for before it is deleted here.
- A file with unsaved edits is left alone until it is saved (then it is a conflict), or has no edits any more (then the host's version comes).
- After a lost connection the user connects again; codetools doesn't by itself, as ssh may ask for a passphrase.
- **Measured** (WSL, Debug build, 5,000 files): watching after 36 ms; 50 changed files told after 143 ms and here 97 ms later.
- **Not seen:** a file that a program keeps open for writing, until it is closed; changes only in git's index.
- Tests: `agent_tests` (`AgentWatch`), `remote_tests` (`RemoteWatch`), a GUI test with a `git switch` on the host.

**As built (RH-6d, 2026-12-31):**

- `RemoteCMakeBackend` with `inPlace` builds in the folder itself; `remote::SaveGate` makes the build wait for the saves. How they work together:
  `design/build-debug-git.md`, "A folder on a host".
- Before each build both sides are compared in full, so also what another program changed a moment ago is there. A file changed on both sides, or one that can't be
  sent, stops the build.
- **Stricter than a build in a terminal:** the build folder must be inside the project, not in `.git` or `.codetools`, and not behind a link that leads out. An
  in-source build is refused, as for a pushed project.
- A build folder that codetools makes gets a `.gitignore` with `*`. Without it, git would list its files until CMake has written its cache, and they
  would be copied here.
- Only CMake projects. A bob project in a host's folder is still built on this computer, as bob's own programs run here.
- Claude and scripts can't start a build or a program there, as in RH-3.
- **Not yet:** the explorer's Products tab stays empty for such a folder, and without a connection the editors use this computer's flags.
- Tests: `remote_tests` (`RemoteBuildInPlace`), a GUI test (F5 with unsaved text in a host folder).

**As built (RH-6e, 2027-01-01):**

- `git::Client` takes a `git::Runner`; `remote::HostGit` is the one over the agent. How they work together: `design/build-debug-git.md`, "A folder on a host".
- The rules for `query()` hold there: no hooks, filters, fsmonitor, pager, external diff or ssh command that the repository names, and no network. The config is
  read again when what is known of it is more than a second old, as its files can't be looked at from here.
- **Questions** come from the agent's own program, over a socket in `~/.codetools/agent/ask-*` (mode 0700), not a port. Only the command's own processes are
  listened to. The dialog's title names the host, since its text comes from there.
- **Different from the design:** git's own files aren't read by path from here; `rev-parse` finds the places, and one small shell line reads the state of a
  merge. `.git` is watched by a job of its own, not by the one for the files.
- **Claude, MCP and scripts** get no git for such a folder, not even the status: those would be processes on the agent.
- **Not yet:** a folder below the repository's top; worktrees and SSH keys of the host in the IDE's dialogs; git before 2.26 there; an action on so many named
  files that they don't fit in one message (48 KB, more than Windows allows here).
- **Not tested:** a Mac (`LOCAL_PEERPID` is written, never compiled), a real network, a home folder on a network drive (it may not allow sockets: nothing can be asked then).
- Tests: `agent_tests` (`AgentGit`), `remote_tests` (`RemoteGit`: a push over ssh with a passphrase, and that nothing the repository names runs), a GUI test.

**The agent on a Mac (2027-01-01):** compiled for arm64 for the first time, with zig from Windows (`-target aarch64-macos.13.0`); one line didn't compile.
`agent_tests` pass on a Mac with macOS 26.7 (watching is by looking every few seconds there, and `contains()` knows only the session). Since
then the build makes `<bin>/agents/codetools_agent-macos-arm64` (`cmake/agent.cmake`) where it finds zig, which `tools/zig/requirements.txt` pins and explains;
the target `agent_tests_mac` makes the tests, to be copied to a Mac and run there. The IDE connects to one.
Building and running there work (2027-01-01). Xcode's `lldb-dap` isn't on the PATH: the agent asks `xcode-select -p`. F5 with the Terminal panel failed there
("Failed to attach to the target process") with developer mode on. Likely cause: lldb-dap attaches to a copy of itself, and Xcode's has no
`get-task-allow`. So F5 on a Mac doesn't use the Terminal panel (`debugsInTerminal`); with that, F5 stops at a breakpoint
and shows the variables (macOS 26.7, Xcode 26.6, 2027-01-01). Not tried: gdb or another LLVM's `lldb-dap` there, core dumps, the editors' headers.
Developer mode must be on (`sudo DevToolsSecurity -enable`): over ssh nobody can answer macOS's question.

**RH-0 to RH-4 against a Mac (2027-01-02, macOS 26.7.3, Xcode 26.6's lldb-dap):** the same tests as for WSL, over ssh on the local network:
`CODETOOLS_TEST_HOST=me@mac remote_tests` (`unittests/remotehost.h`; `CODETOOLS_TEST_SSH_CONFIG` names a file for ssh's `-F`).

- **Works:** install, jobs, terminal, push, CMake build, problems, cancel, targets; launch, steps, conditions, data breakpoints, threads, attach and detach.
  Connecting and one command takes about 0.2 s.
- **Fixed:** the install read past the program; Cancel left ninja's commands running; other threads than the first weren't listed (lldb writes their
  numbers in hexadecimal there).
- **Different there:** a crash is `EXC_BAD_ACCESS`, not `SIGSEGV`, and going on stops at it again, so the program is ended with Stop.
- **Doesn't work:** F5 with the Terminal panel (Xcode's lldb-dap), core dumps, bob programs (bobc here builds for Linux only), the host's headers in the editors.
- **Long paths:** a header of Xcode's SDK has about 130 characters. In a project with a long path its copy here can go over Windows' 260, and then it
  can't be opened from Problems.
- **Not tried:** RH-6 (a folder opened on a Mac), an Intel Mac (no helper program is built for it).

## Security (extends `ide-mcp-security.md`)

- Hosts live in the **user's** settings, never in the project's folder. Opening a project must not cause a connection; the first connection per project asks, and says that a helper program will be installed.
- Host-key checking stays on; unknown keys are shown to the user. Agent forwarding is off unless the user's ssh config turns it on.
- No listening ports on either side.
- The agent runs as the signed-in user, never as root. File writes and deletes are limited to the project's work folder, and to a folder that the user opened and confirmed (RH-6), never through a link. This guards against our own mistakes; it is not a sandbox, since a build can run anything.
- codetools treats what the agent sends as untrusted: size limits, and no file written outside `.codetools/remote/<host>/` and the header cache.
- **MCP / Claude:** it can use a host only after the user picked it for this project, and can't add or change hosts or run agent processes directly. Debugger console commands go behind the full policy level: gdb's `shell` and lldb's `platform shell` run anything on the host. Launch roots need a POSIX version limited to the pushed folder.
- Files that git ignores (`.env`, keys) are already left out by the git file list; the no-git walk needs its own exclude list.

## Steps

| Step | Content | Size | Done when |
|---|---|---|---|
| **RH-0 Connect** | `HostConnection` (ssh, WSL), quoting, probe, host settings, shared askpass, "Open terminal on host" | Small–medium | The IDE connects and shows the host's OS and CPU |
| **RH-1 Agent** | POSIX `Process`, framing, channels, install and version check, host info, static builds | Medium–large | The IDE lists the host's compiler, CMake and debugger versions through the agent; closing the connection leaves nothing running |
| **RH-2 Push** | `RemotePath`, `PathMap`, `RemoteSync`, Push to Host; push and run a program built here | Small–medium | Edit one file, push, only that file is sent; delete and rename work; a file changed on the host stops the push; a bob program built here runs on the host with its output in the IDE |
| **RH-3 Build** | `build::Runner`, `RemoteCMakeBackend`, preset host name, path-mapped problems, cancel | Medium | A compile error on Linux is a squiggle on Windows; Cancel leaves nothing running there |
| **RH-4 Run and debug** | `IDebugSession`, `DapSession`, remote F5 / Ctrl+F5, program input, core dumps | Large | F5 stops at a breakpoint in a Linux program with both LLDB and GDB; panels and MCP debug tools work |
| **RH-5 Linux-aware editing** | Header cache, translated compile commands | Medium | No false errors in a POSIX source file |
| **RH-6 Remote folders** | Files and git live on the host, a synced copy here (see "Opening a folder on the host"); RH-6a to RH-6e built | Very large | Its own steps, RH-6a to RH-6e |

RH-0 to RH-3 are in order. RH-4's interface extraction can start any time, and so can RH-1's POSIX `Process`. RH-5 needs RH-3.

**Tests:** unit tests for quoting, framing (split, oversized and damaged messages), path mapping, push differences and DAP (recorded sessions). The agent's own tests run on Linux with no IDE. Integration tests go against WSL, skipped when it is absent.

**Test projects:** newui's `linuxport` branch and bob. cpp_codetools itself won't build on Linux until feature 36.

**Mac mini:** the same steps should cover it, with an agent built on the Mac and `xcrun lldb-dap`. This would be the register's "Remote build on the Mac mini" idea. macOS signing and debug permission are untested.

## Risks

- **The agent is a second program to build and ship** for each CPU type. Keep it small: no language analysis, no debugger code.
- **DAP adapters differ.** One request ended lldb-dap 18. Keep a table of what works by version, and treat an adapter exit as a normal "debugging ended".
- **One connection carries everything,** so a bug in the channel limits can freeze a debug session during a push. Test exactly that.
- **Dropped connection** ends the build or debug session. Say so, and reconnect on demand, not in a loop. Builds that survive a disconnect are out of scope at first.
- **ssh from Windows, measured in RH-0** (to an sshd in WSL on this computer, so without a real network): connecting and one command 0.11 to
  0.13 s, 0.25 s the first time; round trip on an open connection 0.52 ms median, 0.65 ms at the 95th percentile. A command through `wsl.exe`
  takes 0.08 to 0.15 s. To a Mac on the local network 0.19 to 0.34 s (2027-01-02). Still to try: a slow network.

## Decisions

Agreed 2026-12-29:

- A small agent on the host, over ssh, before push and build; no WSS server or Protobuf.
- LLDB preferred, GDB as the fallback, both through DAP on the host.
- **Files stay on Windows and are pushed** (was open decision 1). Remote folders stay RH-6, a separate decision for later. Before a push
  overwrites or deletes a file, it checks that the host's copy is still what we last sent; if not, it stops and says which files changed.
- **`DapSession` is the debugger for the Linux and macOS ports too** (was open decision 2), with the adapter as a local process; it replaces
  feature 36's LLDB SB API backend. Windows keeps dbgeng. If DAP is too narrow for something, a small helper on LLDB's C++ API covers that part.

- **RH-0 to RH-3 now, in order, on master** (was open decision 3), each meeting its "Done when" against WSL before the next. Then stop: when RH-4
  starts is decided after RH-3.
- **A program built here can run and be debugged on the host, with no build step there** ("Programs built on Windows" below). Push and run
  comes with RH-2, debugging with RH-4.

- **RH-6 is designed before any code** (2026-12-31). If it is built, codetools may write in a host folder that the user picked and confirmed once: never
  through a link out of it, and never over a file that changed there since it was read.
- **RH-6 approved** (2026-12-31) with its recommendations, RH-6a to RH-6d first.

## References

- LLDB remote debugging: https://lldb.llvm.org/use/remote.html
- CLion remote debug, supported clients: https://www.jetbrains.com/help/clion/remote-debug.html
- WinDbg with `gdbserver`: https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/linux-live-remote-process-debugging
- Zed remote development (ssh binary, headless server): https://zed.dev/docs/remote-development
- libssh2 releases: https://libssh2.org/ ; libssh releases: https://gitlab.com/libssh/libssh-mirror/-/tags
