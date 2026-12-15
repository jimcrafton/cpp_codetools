# codetools++ IDE: MCP pipe and tool safety fixes

Status (2026-12-15): review notes on `62ec5bb` ("ide initial code"). Nothing here is built. Small, self-contained fixes;
do them before the Claude panel (`ide-claude-panel-plan.md`), which sends everything through this pipe.

## 1. The pipe is not "only this user"

`mcp::PipeServer` (`src/mcp/pipe.cpp`, `makeInstance`) calls `CreateNamedPipeW` with a null security descriptor. A
named pipe's default security gives full control to LocalSystem, Administrators and the creator owner, and **read
access to Everyone and anonymous**. `ide-plan.md` (I-M, "Transport") says "default security: only this user", which
is not what the code does.

What that allows today:
- **Other users cannot drive the IDE.** Sending a request needs write access, and the bridge opens the pipe for
  read and write. So the read grant alone is low risk.
- **Name squatting is the real risk.** Another local user's process (or anything running in another session) can
  create `\\.\pipe\codetools-mcp-<you>` before the IDE starts. `FILE_FLAG_FIRST_PIPE_INSTANCE` makes the IDE's own
  `start()` fail, and the IDE logs "another codetools already serves". But `codetools_mcp.exe` connects to whatever
  answers on the name. A fake server can then return any text, and Claude reads it as the IDE's answer: file
  contents, build output, "instructions" in a tool result.

### Fix, server side
Build an explicit DACL that grants access to the current user's SID only, and pass it to every `CreateNamedPipeW`
call (the first instance and the later ones in `acceptLoop`).

```cpp
// Once, in PipeServer::start(): "D:P(A;;GA;;;<user SID>)" -- protected DACL, generic all, this user only.
std::wstring sddl = L"D:P(A;;GA;;;" + currentUserSidString() + L")";
PSECURITY_DESCRIPTOR sd = nullptr;
::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr);
SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
// ... CreateNamedPipeW(..., &sa); LocalFree(sd) in stop().
```
`currentUserSidString()`: `OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY)`, `GetTokenInformation(TokenUser)`,
`ConvertSidToStringSidW`. Keep `PIPE_REJECT_REMOTE_CLIENTS`. The default mandatory label (medium, no-write-up) still
keeps low-integrity processes out; no label is needed in the SDDL.

### Fix, client side (the bridge, and `PipeClient` generally)
After `CreateFileW` succeeds and before relaying anything:
1. `GetNamedPipeServerProcessId(pipe, &pid)`.
2. `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)`, `OpenProcessToken(TOKEN_QUERY)`,
   `GetTokenInformation(TokenUser)`, and `EqualSid` with the bridge's own user SID. Refuse on a mismatch.
3. Optional but cheap: `QueryFullProcessImageNameW` equals `<bridge folder>\codetools.exe`. Refuse otherwise, with a
   message naming the process that holds the pipe.
4. On refusal: write a clear error to stderr and exit non-zero. Never fall back to launching a second IDE, because
   the squatter still owns the name.

Put 1–3 in `mcp::PipeClient::connect` behind an option (`verifyServer = true` by default), so `cppdebug_mcp`'s shared
mode gets it too.

### Tests (`test_mcp.cpp`)
- A pipe created by the server has a DACL with exactly one ACE, for the current user (read it back with
  `GetSecurityInfo`).
- A client refuses a server whose image path is not the expected one: start a `PipeServer` in the test process and
  connect with the expected image set to another path.

## 2. The debug-launch limit follows the open folder

`debug_launch` only accepts programs under the open folder. `open_folder` is also an MCP tool, so a client can open
any folder and then launch anything in it. The limit doesn't hold.

Options (pick one):
1. **The user confirms folder changes that come from MCP** (recommended). `open_folder` from MCP shows a non-modal
   banner, "Claude wants to open D:\x: Allow / Deny", and the tool waits (with a timeout) for the answer. A
   folder from the recent-folders list can be pre-approved.
2. **A launch allow-list that does not follow the open folder.** Folders listed in settings, plus the build folders
   of the presets the user has picked.

Either way, the same rule should cover `build_run`/`build_configure` (a build runs arbitrary CMake and compiler code),
since they act on the open folder too.

## 3. Tool policy levels for the IDE's tools

`cppdebug` already has read-only / standard / full levels (`McpPolicy`). The IDE's own tools have none. Add the same
three levels, set in `settings.json5`, applied in `McpController::call` before dispatch:

| Level | Allows |
|---|---|
| read-only | `ide_status`, `list_documents`, `read_document`, `list_commands`, `read_output`, `build_presets`, `build_status`, `build_output`, `list_problems`, debugger inspection |
| standard (default) | adds `open_document`, `edit_document`, `save_document`, `close_document`, `build_select`, `build_configure`, `build_run`, `build_cancel`, debugger run control and breakpoints |
| full | adds `open_folder` without confirmation, `run_command` for every command, `debug_execute`, memory writes |

`run_command` at standard: only commands whose registry entry is marked safe for MCP (a flag on the command, false by
default for anything that deletes, closes without saving, or changes settings).

The Claude panel uses the same levels for its own approval prompts (see `ide-claude-panel-plan.md` §5).

## 4. Smaller items in `PipeServer`

- **Finished client threads are never joined until `stop()`.** `acceptLoop` appends a `std::thread` per connection to
  `clientThreads_`; each bridge session leaves one behind. Fix: each client thread marks itself done (a flag next to
  the thread in the vector); `acceptLoop` joins and removes the done ones before accepting the next client.
- **The per-client line buffer has no limit.** `serveClient` appends to `pending` until it sees `'\n'`. Cap it (for
  example 16 MB, well above the largest `edit_document`); over the cap, answer a JSON-RPC parse error and drop the
  connection.
- **`userPipeName` truncates silently** if `GetUserNameW` fails (empty user part, so every user's IDE gets the same
  name). Fail `start()` instead, or use the user SID string in the name.

## 5. Visibility (already planned, worth doing with the fixes)

`ide-plan.md` I-M says the status bar shows a connected client and its last call, and Output logs every call. Add to
that: the connecting process's image name and PID (from `GetNamedPipeClientProcessId` on the server side), so the user
can see *what* is driving the IDE.

## 6. Order

1. Server DACL + client verification + tests (§1).
2. Thread reaping, line cap, user-name failure (§4).
3. Policy levels (§3), then the `open_folder` confirmation (§2) on top of them.
4. Client process name in the status bar and Output (§5).
