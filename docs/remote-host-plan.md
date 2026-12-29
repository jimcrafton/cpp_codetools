# Remote host development: plan

*Drafted 2026-12-29 against commit 6513e49; revised the same day: a small agent on the host comes first, and LLDB is the preferred debugger. Proposed as roadmap feature 41 (the repo's `docs/feature-roadmap.md` uses numbers up to 40). Nothing here is built.*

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
| musl toolchain | Build time only | The agent | One static binary runs on any distro; one build each for x86_64 and arm64 |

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
| `codetools_askpass` and `GitCredentials` (sets `SSH_ASKPASS`) | Passphrase and host-key questions; pull the pipe and dialog out of `ide/git` for both to share |
| Custom terminal profiles | A remote shell works today: `Dev box = ssh -t me@devbox` in `CodeTools.terminal.profiles` |
| `setProjectCompileDatabase()` | Points the editor at a translated `compile_commands.json` |
| Panels read `dbg::Snapshot`, `StackFrame`, `Variable` | The debugger UI can stay the same over another session type |

**What assumes Windows today**

- `BuildSession` runs each step in its own `build::Process`, on this computer. It needs an interface for "run this and give me its output", with a local and a remote version.
- `presets.cpp` expands `${hostSystemName}` to `"Windows"`. Presets for a remote need `"Linux"`, or their `condition`s give the wrong list.
- `std::filesystem::path` on Windows does not treat `/home/me/a.cpp` as absolute, so `DiagnosticParser::resolve` and `absolutize` in `compileflags.cpp` would mangle remote paths.
- `DebugController` and `DebugService` hold a concrete `DebugSession`; there is no interface to put a second debugger behind.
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

### Agent (`codetools_agent`)

- C++17, std + POSIX + json5. A new target in this repo; shares `include/remote/` (messages, framing) with the IDE.
- **Install:** codetools ships the Linux binaries, sends the right one through ssh to `~/.codetools/agent/<version>/`, and checks its hash. No download by the host, no root. For another CPU type: build it on the host from source.
- **Version:** the first message carries it; a mismatch means install the matching one. No compatibility between versions to maintain.
- **Framing:** header length, payload length, a JSON header, raw bytes. A fixed marker comes first, because login scripts can print text before the agent starts.
- **Channels:** each file transfer, process and debugger has its own number. Send in small pieces with a limit per channel, so a large push does not hold up debugger stepping.
- **Operations, first version:** host info and tools found; file hashes for a folder; write, delete and read files; start a process (arguments, folder, environment), its input, output, signal and exit code. Later: file watching, a terminal.
- **Processes** each run in their own process group, so Cancel ends the whole tree. When the connection closes, the agent ends everything it started, then itself.

### Paths

- `RemotePath` is a string-based POSIX path type, not `std::filesystem::path`. `PathMap` converts both ways for one project and host: source folder, build folder, header cache.

### Push (`RemoteSync`)

1. File list: `git ls-files --cached --others --exclude-standard` through `git::Client::query()`; without git, a folder walk with default excludes. `.git` and build folders are never sent.
2. The agent returns the hashes of what the host has (cached by size and time); codetools sends only what differs. Each file is written to a temporary name, then renamed.
3. Delete on the host only files that *we* pushed earlier and that are gone locally. Never clear a folder we did not create.
4. Runs before each remote build, after unsaved files are saved. Also a command: **Push to Host**.

Details that will bite otherwise:

- **Timestamps:** use the host's clock for written files. Otherwise clock differences make Ninja skip or repeat work.
- **Executable bits:** Windows has none. Take them from the git index (`100755`), or scripts won't run.
- **Line endings:** with `core.autocrlf`, a `#!/bin/sh` script arrives with CRLF and fails. Warn and suggest `.gitattributes`; do not rewrite silently.
- **Two PCs, one host:** the desktop and the laptop must not overwrite each other, so the folder name carries a per-machine id.
- **Names that differ only in case** are legal on Linux and not on Windows: report them.

### Build (`RemoteCMakeBackend`)

- Same presets, picker and Build commands. The picker gets a host next to the preset; "This computer" is the default.
- `build::Runner`: a small interface for what `BuildSession::step` does with `Process` (start, output lines, kill, wait). The local one wraps `Process`; the remote one is an agent process channel. Cancel then works the same way in both.
- Remote runs start from the host's environment, never from this computer's.
- Configure writes the CMake File API query on the host, then fetches the reply and `compile_commands.json` into `.codetools/remote/<host>/`. Targets come from `cmakemodel` as now.
- A parser wrapper maps host paths to local ones before `DiagnosticParser`, so problems, squiggles and Ctrl+click in Output work. A file with no local copy (a system header) opens read-only, fetched on demand.

### Run and debug

- Pull an interface, `dbg::IDebugSession`, out of `DebugSession`'s public methods. The dbgeng class implements it unchanged. `DebugController` and `DebugService` take the interface. Do this first and on its own; the existing tests cover it.
- `dbg::DapSession` implements it over a DAP client: launch, attach, breakpoints with conditions and hit counts, stepping, stack, locals, evaluate, memory, disassembly, threads, modules. Its pipe is an agent channel, or a local process.
- **Which debugger:** `lldb-dap` 20 or later (also found as `lldb-dap-20` and so on), else GDB 14 or later, else say what to install. The user can choose per host. An older `lldb-dap` is used only when picked by hand.
- **Why LLDB first:** its expressions are evaluated by Clang, it can match our LLVM version, and it is the native debugger on macOS. GDB stays because many Linux machines have only that, and because GCC ships GDB printers for its own standard library.
- **If DAP is too narrow** for something, use the debugger's console first. After that, a separate helper on the host built on LLDB's C++ API, not a change to the agent.
- `LaunchOptions` gains the host and a `RemotePath` program; `SymbolPath` stays Windows-only. Remote launch settings also need environment variables (`DISPLAY`, `WAYLAND_DISPLAY` for GUI programs).
- Exceptions: Windows codes don't apply. `ExceptionPolicy::breakOnCpp` maps to DAP's exception filters; signals show their name in `StopInfo::text`.
- **Program input:** first version shows output only. Interactive programs come next, through DAP's `runInTerminal` and a terminal tab.
- **Attach** may be refused by `kernel.yama.ptrace_scope`. Explain it in the error; do not change the host's setting.

This differs from feature 36, which plans the Linux port's debugger on LLDB's SB API. `DapSession` would serve the local Linux and macOS ports too, so I suggest it replaces that item: one backend instead of two.

### Editing Linux code on Windows (RH-5)

Without this, a file that includes `<unistd.h>` shows false errors, and `#ifdef __linux__` code is faded.

- Ask the host's compiler for its include folders and target (`g++ -E -v`), and copy those folders once into a local header cache, links resolved.
- Write a translated `compile_commands.json`: host paths mapped to the project and the cache, `--target=<host triple>` added, GCC-only flags dropped. Hand it to `setProjectCompileDatabase()`.
- The cache is on a local drive, so the `LocalFiles` protection keeps working.
- Known gap: a few Linux kernel headers differ only in case.

## Security (extends `ide-mcp-security.md`)

- Hosts live in the **user's** settings, never in the project's folder. Opening a project must not cause a connection; the first connection per project asks, and says that a helper program will be installed.
- Host-key checking stays on; unknown keys are shown to the user. Agent forwarding is off unless the user's ssh config turns it on.
- No listening ports on either side.
- The agent runs as the signed-in user, never as root. File writes and deletes are limited to the project's work folder, with links resolved before the check. This guards against our own mistakes; it is not a sandbox, since a build can run anything.
- codetools treats what the agent sends as untrusted: size limits, and no file written outside `.codetools/remote/<host>/` and the header cache.
- **MCP / Claude:** it can use a host only after the user picked it for this project, and can't add or change hosts or run agent processes directly. Debugger console commands go behind the full policy level: gdb's `shell` and lldb's `platform shell` run anything on the host. Launch roots need a POSIX version limited to the pushed folder.
- Files that git ignores (`.env`, keys) are already left out by the git file list; the no-git walk needs its own exclude list.

## Steps

| Step | Content | Size | Done when |
|---|---|---|---|
| **RH-0 Connect** | `HostConnection` (ssh, WSL), quoting, probe, host settings, shared askpass, "Open terminal on host" | Small–medium | The IDE connects and shows the host's OS and CPU |
| **RH-1 Agent** | POSIX `Process`, framing, channels, install and version check, host info, static builds | Medium–large | The IDE lists the host's compiler, CMake and debugger versions through the agent; closing the connection leaves nothing running |
| **RH-2 Push** | `RemotePath`, `PathMap`, `RemoteSync`, Push to Host | Small–medium | Edit one file, push, only that file is sent; delete and rename work |
| **RH-3 Build** | `build::Runner`, `RemoteCMakeBackend`, preset host name, path-mapped problems, cancel | Medium | A compile error on Linux is a squiggle on Windows; Cancel leaves nothing running there |
| **RH-4 Run and debug** | `IDebugSession`, `DapSession`, remote F5 / Ctrl+F5, core dumps later | Large | F5 stops at a breakpoint in a Linux program with both LLDB and GDB; panels and MCP debug tools work |
| **RH-5 Linux-aware editing** | Header cache, translated compile commands | Medium | No false errors in a POSIX source file |
| **RH-6 Remote folders** (separate decision) | Files, git, index and search live on the host | Very large | — |

RH-0 to RH-3 are in order. RH-4's interface extraction can start any time, and so can RH-1's POSIX `Process`. RH-5 needs RH-3.

**Tests:** unit tests for quoting, framing (split, oversized and damaged messages), path mapping, push differences and DAP (recorded sessions). The agent's own tests run on Linux with no IDE. Integration tests go against WSL, skipped when it is absent.

**Test projects:** newui's `linuxport` branch and bob. cpp_codetools itself won't build on Linux until feature 36.

**Mac mini:** the same steps should cover it, with an agent built on the Mac and `xcrun lldb-dap`. This would be the register's "Remote build on the Mac mini" idea. macOS signing and debug permission are untested.

## Risks

- **The agent is a second program to build and ship** for each CPU type. Keep it small: no language analysis, no debugger code.
- **DAP adapters differ.** One request ended lldb-dap 18. Keep a table of what works by version, and treat an adapter exit as a normal "debugging ended".
- **One connection carries everything,** so a bug in the channel limits can freeze a debug session during a push. Test exactly that.
- **Dropped connection** ends the build or debug session. Say so, and reconnect on demand, not in a loop. Builds that survive a disconnect are out of scope at first.
- **ssh from Windows is untested here.** Measure in RH-0: time to connect, and round trip on an open connection.

## Decisions

Agreed 2026-12-29:

- A small agent on the host, over ssh, before push and build; no WSS server or Protobuf.
- LLDB preferred, GDB as the fallback, both through DAP on the host.

Still open:

1. Files stay on Windows and are pushed (what this plan assumes), or go straight to remote folders?
2. `DapSession` as the debugger for the Linux and macOS ports too, replacing feature 36's SB API plan (recommended)?
3. Where it goes in the sequence: RH-0 to RH-3 are mostly independent of the editor work and could be a parallel lane.

## References

- LLDB remote debugging: https://lldb.llvm.org/use/remote.html
- CLion remote debug, supported clients: https://www.jetbrains.com/help/clion/remote-debug.html
- WinDbg with `gdbserver`: https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/linux-live-remote-process-debugging
- Zed remote development (ssh binary, headless server): https://zed.dev/docs/remote-development
- libssh2 releases: https://libssh2.org/ ; libssh releases: https://gitlab.com/libssh/libssh-mirror/-/tags
