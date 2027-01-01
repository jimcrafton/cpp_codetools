# Automation and safety

Three things besides the user can drive the IDE: outside MCP clients, the Claude panel, and Python scripts. They share one
implementation and differ in what they may do.

```
 outside client --> codetools_mcp.exe --+
                                        +--> named pipe --> McpController --+
 Claude panel --> Python sidecar -------+    (policy, questions)            |
                  (through the same bridge)                                 +--> scripting::IdeHosts --> controllers
                                                                            |    (ide/hosts/)
 Python Console, script files --> codetools module -------------------------+
```

## Host interfaces

`include/scripting/idehosts.h` declares one abstract class per area (documents, build, CMake, classes, symbols, git, Designer, debugger,
creating, terminal, profiles, ...) with plain data in and out. `ide/hosts/` implements them. MCP handlers and Python bindings translate and call.

- A host method does the operation and throws `HostError` with a message meant for the user.
- **Who may call it is not the host's business.** Policy and questions belong to `McpController`. Python has the user's own rights, except on remote hosts
  (`Command::usesHost`): only the user connects, pushes, runs or builds there.
- MCP's `debug_*` tools go to `dbg::DebugService` directly; Python reaches the same service through `DebuggerHost`.

## The MCP server

The IDE listens on `\\.\pipe\codetools-mcp-<user>`. The pipe's access list has one entry, the current user. The bridge refuses a server
that isn't this user's `codetools.exe`, and starts the IDE if none is running unless given `--no-launch`.

Tools are declared in `ide/McpTools.cpp` and handled in `ide/McpController.cpp` and `ide/Mcp*Tools.cpp`. Quick ones run on the UI thread;
long waits (builds, the debugger, some parses) stay on the pipe's thread so the window keeps working.

### Three gates

1. **Policy** (`McpPolicy.cpp`): every tool has a level, `read-only`, `standard` or `full`. The user's setting decides which are offered.
   A tool missing from the tables counts as `full`, so forgetting to classify one is safe.
2. **Paths**: a path argument is checked before anything touches it. One on another computer is refused or asked about. Changing a file
   outside the open folder asks the user first.
3. **Questions** (the bar at the top of the window): some tools ask every time at every level.

| Asks every time | Why |
|---|---|
| `run_script` | A script can do anything the user can |
| `terminal_run`, unless that exact command is always allowed | The same |
| `git_commit` | Changes history, and runs hooks |
| `new_project` | Writes outside the folder and runs its CMake files |

What is shown is what happens. If the script, the files to commit or the template changed between the question and the answer, the call is
refused. There are no MCP tools for fetching, pulling, pushing or switching branches, and those commands are `userOnly`; what
remains is a shell command through `terminal_run`, which asks.

The threat model, each rule and its tests are in [ide-mcp-security.md](../ide-mcp-security.md). Read it before changing any of this.

### Whose edit was it

`McpController` records edits made for a client. The status bar shows the last call, Output lists every call with the client's process
name (taken from Windows, not from the client), and the Claude panel uses the record for "Undo this turn".

## The Claude panel

The panel runs the Claude Agent SDK in a separate process, `tools/claude_panel/claude_panel.py` under the bundled Python. A crash
there can't take the IDE down.

| Piece | Job |
|---|---|
| `claudepanel::SidecarHost` | Starts the process in a job object; exchanges JSON, one message per line |
| `claudepanel::Approvals` | Decides which tool calls need a card, and queues the cards |
| `Conversation`, `ConversationStore`, `MessageLog`, `UsageTracker` | State without views |
| `ClaudeController` | Joins these to the IDE: context, commands, undo per turn |
| `ClaudePanel`, `ClaudeLogView` | Views |

- **Its tools are the IDE's MCP tools.** The engine's own editing and shell tools are switched off, so every change goes through the editor
  and every command runs in view, in the Terminal panel.
- **It never asks twice.** Tools that `McpController` asks about get no card in the panel.
- **Billing is a hard rule.** The sidecar's environment is built from an allowlist, so a stray `ANTHROPIC_API_KEY` can't redirect
  billing. Reaching a limit ends the turn with no retry. Any sign of paid usage stops the panel until the IDE restarts. Both sides
  enforce this. Don't add a way past it without a separate review ([ide-claude-panel-plan.md](../ide-claude-panel-plan.md), section 5a).

Tests use `fake_sidecar`, which plays scripted scenarios over the real protocol. No test calls the real service.

## Python

`scripting::ScriptConsole` embeds one CPython interpreter, isolated from any Python on the machine. A script runs on its own thread and
its calls into the IDE run on the UI thread, so the window stays alive. One run is one undo step.

Nothing runs by itself: opening a folder never starts its scripts. The API's exact signatures are kept in
`unittests/data/codetoolsPythonApi.txt`, and `scripting_tests` fails when they change. The user's reference is
[py-codetools-module.md](../py-codetools-module.md).

## The terminal

`ide/terminal/` is a terminal emulator on ConPTY:

- `PtySession` runs the shell in a job object.
- `VtParser` reads the escape sequences and `TerminalGrid` holds the screen and scrollback. Both are free of UI and tested on recorded output.
- `TerminalView` draws and takes input.

`CommandRun` runs a command for `terminal_run` in a tab marked for Claude. `CommandMatch` decides whether a command is plain enough
to be always allowed: one exact command, no shell syntax, run without a shell. `FolderWatch` reports the files it changed.

## Rules for new code

- Nothing read from the opened folder may grant a permission or start a program.
- Check a path with `paths::CheckedPath` before opening it, if any part came from a file, a client or a project.
- Give a new MCP tool a policy level and, if it takes a path, an entry in the path table.
- Wrap a command in `mcpSafe` only if it is harmless without a question.
- Pass child processes only the environment they need.
