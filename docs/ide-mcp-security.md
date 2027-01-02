# codetools++ IDE: MCP pipe and tool safety fixes

Status (2026-12-17): **complete.** §1–§5 and the paths gate (§2) are built and tested; each section has its own status note.
These were review notes on `62ec5bb` ("ide initial code"), done before the Claude panel (`ide-claude-panel-plan.md`), which
sends everything through this pipe.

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

Put 1–3 in `mcp::PipeClient::connect` behind an option (`verifyServer = true` by default), so any later pipe client
(for example a shared mode for `cppdebug_mcp`, `debugger-plan.md` Phase 5, if it's ever built) gets it too.

### Tests (`test_mcp.cpp`)
- A pipe created by the server has a DACL with exactly one ACE, for the current user (read it back with
  `GetSecurityInfo`).
- A client refuses a server whose image path is not the expected one: start a `PipeServer` in the test process and
  connect with the expected image set to another path.

**Status (2026-12-15): built.** Server: protected DACL `D:P(A;;GA;;;<user SID>)` on every instance; `start()` fails on an
empty name or SID. Client: `PipeClient::connect` checks the user SID by default, and an optional image *file name*
(`ConnectOptions::serverImageName`). Step 3 checks the file name `codetools.exe` only, not `<bridge folder>\codetools.exe`,
because a bridge in `build/Debug` and an IDE in `out/ninja/ninja-debug` must still meet (decision 2026-12-15). A refusal
exits non-zero and does not launch. Tests: `McpPipe.TheDaclGrantsOnlyTheCurrentUser`,
`McpPipe.AClientRefusesAServerWithAnotherImageName`, `McpPipe.TheNameAndSidComeFromTheCurrentUser`.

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

**Status (2026-12-15): built, option 1.** Below the full policy, `open_folder` from MCP opens at once only the folder
already open or one the user chose "Always allow" for (kept in the session file, `mcpApprovedFolders`). Otherwise a bar under
the menu (`mcpRequestBar` in `codetools.newui`) says "An MCP client wants to open the folder ..." with Allow / Always
allow / Deny; the call waits on the pipe thread, and no answer within 60 s counts as Deny. One request at a time; closing
the IDE answers Deny. There is no recent-folders list yet, so nothing else is pre-approved. Builds and `debug_launch`
act on the open folder, which is now always one the user opened or approved, so they need no rule of their own. Full
skips the question. Tests: `codetools_guitests` `CodetoolsMcpGui.OpenFolderFromMcpWaitsForTheUsersAnswer` (Deny,
Always allow, Allow and the remembered folder, clicked with real input).
Files too (2026-12-15, later): `edit_document`, `save_document` and applied `cmake_*` edits change a file under the open
folder without asking; outside it, the same bar names the file and the tool ("wants to change X, outside the open
folder"). Allow lasts until codetools closes; Always allow is kept for this folder, outside it (`mcpApprovedFiles` in its private state, ide-plan.md I-2). The check
(`McpPolicy::resolvesUnder`) follows symlinks and junctions in both the file and the open folder (`weakly_canonical`,
so a file not created yet is resolved through its existing folders), then compares ignoring case and separators; a
path that can't be resolved counts as outside. For `cmake_*` the file checked is the one the edit is planned against;
a dry run is not checked. Remaining gap: the check and the write are separate steps, so a link swapped in between is not
caught. Tests: `McpPolicy.UnderTheOpenFolderIsLexicalAndIgnoresCaseAndSeparators`,
`McpPolicy.ALinkUnderTheOpenFolderThatPointsOutsideIsOutside` (junction; its file-symlink part skips without
Developer Mode or elevation), `CodetoolsMcpGui.ChangingAFileOutsideTheOpenFolderAsksTheUserFirst`.

Review follow-ups (2026-12-15, after `7c5490b`, `244806b`), all on the same bar (`McpPolicy::asksFirst`,
`McpController::check`):
- **`debug_attach` asks every time.** The question names the target from the OS, "attach the debugger to ping.exe
  (pid 1234)" (`mcp::processImage`); a pid with no process is refused without asking. "Always allow" is hidden and
  nothing is remembered. Once allowed, the attach runs on the pipe thread like the other debug tools (it blocks until the
  attach break).
- **`debug_open_dump`** opens a dump under the launch roots (the open folder) without asking; anything else asks
  ("open the crash dump X, outside the open folder"). Allow lasts until codetools closes; Always allow joins
  `mcpApprovedFiles`.
- **`close_document` with `discard:true`** asks when the document has unsaved edits that did not come from MCP. After
  each `edit_document` the IDE keeps a hash of the document's text and whether the edit started from a saved or MCP-only
  state; a discard closes without asking only when the text still matches that hash and every edit since the save was
  MCP's. A user edit, or an MCP edit made on top of a user edit, asks. Saving or closing drops the record. "Always
  allow" is hidden.
- **No folder open refuses every launch** explicitly: `DebugService::refuseAllLaunches()` (`launchesRefused()`), which
  `setLaunchRoots` clears. It replaces the old `L"\\?\nowhere"` root, whose `\n` was a newline. An empty root list still
  means "no limit" (`cppdebug_mcp` without `--root`). `debug_launch` then says "no folder is open, so nothing may be
  launched", and `debug_source` reads only files on the stack.
At the full policy none of these ask.
Tests:
- `codetools_guitests` `CodetoolsMcpGui.AttachingTheDebuggerAsksEveryTimeAndNamesTheTarget`: Deny, Allow (a real
  attach to a ping.exe the test starts, then detach), asked again, and an unknown pid.
- `CodetoolsMcpGui.ADumpOutsideTheOpenFolderAsksFirst`.
- `CodetoolsMcpGui.DiscardingEditsThatDidNotComeFromMcpAsksFirst`: MCP-only edits, then typed input, then an MCP edit
  on top.
- `cppdebug_tests` `DebugService.DrivesASessionItDoesNotOwn` (refuse-all).

Second review (2026-12-15, after `10d579e`):
- **A relative dump path is refused** ("the dump path must be absolute"), without asking. Before, it went straight to
  `DebugSession::openDump`, which opened it from the IDE's working directory, past the launch-root check.
- **Symbol paths.** `symbolPath` on `debug_launch`, `debug_open_dump` and `debug_attach` needs no question only when
  `McpPolicy::localSymbolPath` accepts it. That means `;`-separated drive-letter folders, and `srv*`/`cache*`
  elements made of drive-letter folders, empty parts (the default cache) and `https://msdl.microsoft.com/download/symbols`.
  Anything else asks on the bar and names the path: a `\\server` path (dbgeng would send the user's NTLM credentials to
  it), another server, `symsrv*dll*...`, `\\?\` or a relative path. `debug_launch` is now guarded for this alone.
  A symbol path is allowed per call: "Always allow" is hidden and nothing is remembered. The full policy skips the
  question. `cppdebug_mcp` on its own has no bar, so `DebugService` refuses a non-local `symbolPath` on
  launch/attach/open_dump below the full policy. The rule is `mcp::localSymbolPath`, shared with the IDE. The IDE asks
  instead, and turns that refusal off with `setHostChecksSymbolPaths(true)`. Test:
  `DebugService.ASymbolPathThatIsNotLocalNeedsTheFullPolicy`.
- **Dump approvals are their own list** (`mcpApprovedDumps` in the folder's private state, plus the until-close list). Allowing a dump
  to open no longer lets `edit_document`/`save_document` change that file without asking.
- **`debug_attach` checks it is still the same process.** `check()` records the target's creation time
  (`mcp::processImage(pid, image, &created)`). Right before attaching, on the pipe thread, it looks again: if that pid
  is no process, has exited, or was created at another time (a reused pid), the call fails with "the process exited".
  `processImage` now also treats a process that has exited as gone, even while a handle keeps its pid taken. A small
  gap remains between that last look and dbgeng's own attach.
Tests:
- `McpPolicy.ASymbolPathIsLocalOnlyForLocalFoldersAndTheMicrosoftServer`.
- `McpPipe.AProcessIsKnownByItsImageAndCreationTime`.
- `CodetoolsMcpGui.ASymbolPathThatIsNotLocalAsksFirst`: a local cache plus the Microsoft server with no question; a UNC
  path asked and denied; another server on a dump inside the folder asked.
- `ADumpOutsideTheOpenFolderAsksFirst` adds the relative path, and an edit of an allowed dump that still asks.
- `AttachingTheDebuggerAsksEveryTimeAndNamesTheTarget` adds a target killed while the bar is up: Allow, then "the
  process exited".

Symbol-path follow-up (2026-12-15): **one path classifier, mapped drives, and PDB paths recorded in binaries.**
- **`paths` library** (`include/paths`, `src/paths`, `paths_tests`). `CheckedPath::check()` is the only way to make one.
  Its kind is fixed when it is built: `LocalDrive`, `RemoteDrive` (a drive letter mapped to a share, from
  `GetDriveTypeW`), `Unc` (`\\server\share`, `\\?\UNC\`, `\??\UNC\`), `Device` (`\\.\`, other `\\?\`/`\??\` forms),
  `Url`, `Relative` or `Empty`. `\\?\X:\` counts as a drive path. For the part that exists, each reparse point's target
  is read with `FSCTL_GET_REPARSE_POINT` on a handle opened with `FILE_FLAG_OPEN_REPARSE_POINT`, never followed. The path
  is classified by where it leads, so `C:\syms` -> `\\server\share` is `Unc`. A link whose target can't be read is
  `Device`.
  - `LocalPath::from(CheckedPath)` is the only way to get a `LocalPath`. `SymbolPath::parse` replaces
    `mcp::localSymbolPath`, which is removed: each folder and each `srv*`/`cache*` part is a `CheckedPath`, and
    `remoteParts()` names the ones that are not local.
  - The drive-type lookup can be replaced (`setDriveTypeFunction`), so the mapped-drive case is tested without a real
    mapped drive.
  - `McpPolicy::resolvesUnder` compares the link-resolved targets from `CheckedPath`; before, it used `weakly_canonical`,
    which opened through links.
- **Mapped drives (part 2).** All three checks go through `paths`:
  - The IDE's symbolPath question uses `SymbolPath::remoteParts`, and the question names those parts.
  - `cppdebug_mcp`'s refusal uses `SymbolPath`. It now also refuses a `debug_open_dump` path that is not on a local
    drive, below the full policy.
  - The IDE's dump check is now `McpPolicy::dumpNeedsNoQuestion`. A dump on a mapped drive or a share always asks, even
    under the open folder, and the question says opening it sends the user's sign-in to that host.
  - `DebugSession::attach`/`openDump`, `LaunchOptions::symbolPath` and `DebugController` take `paths::SymbolPath` and
    `paths::CheckedPath`. `openDump` refuses a device, URL or empty path.
- **PDB paths recorded in binaries (part 3).** Each exe and DLL records a PDB path in its CodeView (RSDS) entry, and
  dbgeng used to try that path. If it is a `\\server` path, dbgeng contacts that host and sends NTLM credentials, with
  no `symbolPath` argument needed: an exe built from a hostile repo, or any DLL it loads, is enough.
  - Every session (IDE, `cppdebug_mcp`, testharness) now sets `SYMOPT_IGNORE_CVREC`.
  - On `CreateProcess`/`LoadModule`, and for all modules at the first stop (dumps, modules that were loaded before
    attaching), `followRecordedPdb` reads the record itself with `dbg::recordedPdbPath`: PE headers -> debug directory
    -> CODEVIEW -> path, from target memory. For a dump it falls back to the module list's `CvRecord`.
  - If the PDB path and its folder are `LocalDrive`, the folder is added through `appendSymbolFolder(const LocalPath&)`,
    once per folder.
  - A bare name (`ntdll.pdb`, as Windows' own DLLs record) is skipped silently: there is nothing to follow.
  - Anything else gets one console line: "not loading symbols from the path recorded in X.dll: \\server\...; add a
    local symbol folder to load them". The module's file name comes from the image handle, because dbgeng names a
    module after its recorded PDB.
  - **Appending mid-session (3c), measured:** when the folder is appended, the module's symbols are still deferred
    (`DEBUG_SYMTYPE_DEFERRED`), for the exe, for a DLL that loads while the target runs, and for a dump. Later lookups
    find the PDB in the new folder, so no reload is needed.
  - The one thing that did miss it: a source breakpoint waiting for that DLL had already been evaluated before the load
    event reached us, so it stayed pending and never hit. After appending, `rebindPending()` sets each pending source
    breakpoint's expression again, and it binds. Without that, the test fails.
  - `Reload("/f <module>")` from inside the load event fails with 0x80070012, and wasn't needed.
- Tests:
  - `paths_tests`: every kind, including `\\?\UNC\`, `\??\UNC\`, `\\.\pipe\x`, a URL, a relative path, a faked mapped
    drive, junctions (one written directly with `FSCTL_SET_REPARSE_POINT` to `\??\UNC\127.0.0.1\share`), and a symlink
    to `\\127.0.0.1\share`, skipped without Developer Mode or elevation.
  - `McpPolicy.AMappedDriveIsNotLocalForDumpsOrSymbols`.
  - `DebugService.AMappedDriveOrShareIsNotLocal`.
  - `DebugPdbPaths.*`:
    - The RSDS reader on the fixture exe, mapped as an image.
    - Line numbers with the PDB next to the exe.
    - Line numbers when each PDB, exe and DLL, is only at its recorded path in a folder of its own; the DLL loads after
      a breakpoint is set in it.
    - A copy patched to record `\\127.0.0.1\x\y.pdb`: one console line, and with `!sym noisy` and `.reload /f`,
      `127.0.0.1` appears nowhere else and the module has no PDB symbols.
    - A dump opened with a symbol path that has no PDB still finds its lines.
    - A device, URL or empty dump path is refused.

Path-argument follow-up (2026-12-15, after 4316c30/6144cef): **classify every path argument before anything touches it.**
Several tools touched a path before checking where it led, and so sent the user's NTLM sign-in to a `\\server` host:
`open_folder` (`is_directory` before the question), `open_document`/`read_document` (no check at all), `samePath`/`pathKey`
(`weakly_canonical` when the approval lists weren't empty), `DebugService`'s `underAny` (`weakly_canonical` before
refusing), and `debug_launch`'s `cwd` (never checked).
- **One gate per server.** `mcp::refusePathArguments` (`include/mcp/path_arguments.h`) runs first in
  `McpController::call` (right after the policy check) and in `DebugService::call` (after argument validation). It runs
  `CheckedPath::check` on every path argument of the tool. Below the full policy, `Unc`, `RemoteDrive`, `Device` and
  `Url` are refused, naming the kind ("is on a network share: opening it would send your Windows sign-in to that host").
  `Relative` and `Empty` pass: `cmake_*` take paths relative to the source folder, and the tools refuse what they can't use.
  - Dumps keep their question: in the IDE (and any host that calls `setHostChecksSymbolPaths(true)`), a
    `debug_open_dump` path is let through to `check()`, which asks. Standalone `cppdebug_mcp` refuses it.
  - **The table:** `mcp::pathArguments()` lists the path arguments by tool: `path` (`open_folder`, `open_document`,
    `read_document`, `edit_document`, `format_document`, `save_document`, `close_document`, `cmake_add_source`, `cmake_remove_source`,
    `debug_open_dump`), `exe` and `cwd` (`debug_launch`), and `file` (`debug_source`, `debug_set_breakpoint`,
    `debug_run_to`); since NP-4 also `path` (`new_file`) and `folder` (`add_target`, `new_project`). It lives in the `mcp` lib, not in `ide/McpPolicy`, because `cppdebug_mcp` needs it too; `mcp` now
    links `paths`. The IDE's tool definitions moved to std-only `ide/McpTools.cpp` (`codetools::ideTools()`), so a unit
    test can see them.
- **The helpers are safe on their own.** `pathKey`/`samePath` and `underAny` compare `CheckedPath::target()`, which
  reads link targets and never opens a share. `open_folder` calls `is_directory` before the question only for a
  `LocalDrive` path.
- **`LocalPath` holds `CheckedPath::target()`**, where the path led when it was checked, not the text as given. A link
  changed after the check can't redirect it.
- Tests:
  - `McpPathArguments.EveryToolParameterThatNamesAPathIsInTheTable`: every `ToolInfo` parameter named
    path/exe/cwd/file/folder (IDE tools and all debug commands) is in the table, and every row names a real parameter.
  - `McpPathArguments.AShareIsRefusedForEveryPathArgumentBelowFull`, `EachKindIsNamedAndLocalOrRelativePathsPass`.
  - `McpPathArguments.TheDebuggerRefusesSharesBeforeTouchingThem`: launch exe, launch `cwd`, dump, source, breakpoint
    and run-to with `\\127.0.0.1\x`: each is refused, the session stays idle with no breakpoints, and `paths`'
    touch hook (`setTouchObserver`) saw no `\\` path. `TheLaunchRootCheckDoesNotTouchAShare` does the same at full,
    past the gate.
  - `Paths.ALocalPathHoldsWhereItsLinkLedWhenChecked`.
  - `CodetoolsMcpGui.APathOnAShareIsRefusedBeforeAnythingTouchesIt`: each IDE and debug tool with `\\127.0.0.1\x` gets
    the gate's own message, with no question, nothing opened and the debugger idle; a dump on the share is still asked.
  - Limit: the touch hook sees only the `paths` library's own filesystem calls, not `std::filesystem`. Elsewhere, the
    proof is that the refusal comes from the gate, which runs before any tool code.

## 3. Tool policy levels for the IDE's tools

`cppdebug` already has read-only / standard / full levels (`McpPolicy`). The IDE's own tools have none. Add the same
three levels, set in `settings.json5`, applied in `McpController::call` before dispatch:

| Level | Allows |
|---|---|
| read-only | `ide_status`, `list_documents`, `read_document`, `list_commands`, `read_output`, `usage_report`, `build_presets`, `build_status`, `build_output`, `list_problems`, debugger inspection |
| standard (default) | adds `open_document`, `edit_document`, `format_document` (counts as an `edit_document`), `save_document`, `close_document`, `build_select`, `build_configure`, `build_run`, `build_cancel`, debugger run control and breakpoints |
| standard | also `run_script` (asked every time, see "Scripts") and `script_cancel`; `script_status` is read-only |
| standard | also `new_file`, `add_target` and `new_project` (see "Creating"); `project_templates` is read-only |
| standard | also `terminal_run` (asked every time unless the user always allows that command, see "Commands") and `terminal_cancel`; `terminal_output` is read-only |
| standard | also `profile_start` and `profile_stop` (see "Profiles"); `profile_list` and `profile_report` are read-only |
| full | adds `open_folder` without confirmation, `run_command` for every command, `debug_execute`, memory writes |

`run_command` at standard: only commands whose registry entry is marked safe for MCP (a flag on the command, false by
default for anything that deletes, closes without saving, or changes settings).

**Scripts (2026-12-23, feature 37 PY-3).** A Python script can do anything the user can, and a client can write the file it then
runs. So `run_script` asks on every call at every level, full included (`McpPolicy::alwaysAsks`), and nothing is remembered. It
takes saved `.py` files under the open folder. The file opens in the editor, the bar names it and its arguments, and the text read
then is what runs; if the file changed or has unsaved edits when the user allows it, it is refused. Commands that run scripts are
`userOnly`: `run_command` refuses them at every level.

What one Allow covers (2026-12-24):
- **The files it can import.** Only the script's own folder is on `sys.path`, so `checkScript` records the text of every other
  `.py` file in it and its subfolders (`ide/scripting/ScriptScope`). The bar names those an MCP client edited or saved this session
  (`McpController::mcpTouched_`, which includes saves by a `run_script` run) and those with unsaved edits. Each name opens the
  file; past four there is a count, and Output lists them all. `startScript` refuses the run if one changed since, on disk or in
  the editor, and names it. During the run an import finder serves the recorded texts and refuses anything else from that folder,
  so neither a new file, an edit made while it runs, nor planted bytecode or a `.pyd` gets in.
- **This run only.** Handlers it gives `codetools.on()` go when it ends. The user's handlers are tagged with their file, and a
  project script's go when another folder opens.
- **Not covered.** Files changed other than through the IDE (a client's own shell or file tools, a script's `open()`) are recorded
  and checked, but not named on the bar: the IDE doesn't know who changed them. Code the script loads by itself (`exec` of a
  file it reads, a folder it adds to `sys.path`) isn't checked; that is in the text the user is shown, or in a recorded file. This
  is not a sandbox: an allowed script can still do anything the user can.

**Creating (2026-12-24, feature 34 NP-4).**
- `new_file` and `add_target` write under the open folder only, at every level: the path given, each source, and then every file of
  the plan are checked (`McpPolicy::resolvesUnder`, links followed) before anything is written. They never write over a file that
  is there. They ask nothing, as `edit_document` doesn't there, and count as MCP's edits: the status line and the turn summary show
  them, and "Undo this turn" takes them back.
- **A target's own question is the user's.** A first GoogleTest target downloads it from github.com. The bar shows the plan's
  question, at the full level too (`McpPolicy::mayQuestion`), with no "Always allow". The answer counts for that question only: if
  the plan asks something else by then, nothing is added.
- **`new_project` asks on every call at every level** (`McpPolicy::alwaysAsks`): it writes outside the open folder, takes over the
  window, and configures, which runs the new project's CMake files. The bar shows the template, name, folder, ticked options, the
  files, and that it opens and runs CMake. If the template's files changed before the answer, nothing is made.
- Templates are the shipped ones and the user's own (beside `settings.json5`), never the open folder's.
- `edit_document` doesn't create files; its error for a missing one names `new_file`.

**Symbols (2026-12-27).**
- `find_references` is read-only and `rename_symbol` standard. `path` is in the path table, so a share is refused before
  anything touches it, and a file outside the open folder asks first, as for `read_document` and `edit_document`. A relative
  path is resolved against the folder before that check, so `..` asks too.
- That question covers the named file only. A rename that would change any file outside the open folder is refused whole
  (`McpPolicy::resolvesUnder`, links followed), even when the named file was allowed.
- It edits the editors' text, not the disk, as one undo step; it counts as MCP's edits, and "Undo this turn" takes it back.
- `find_references` shows lines of files in the folder the client didn't name. It could read those anyway.
- `workspace_symbols` and `search_files` are read-only and take no path: they read the open folder only. The search never follows a
  link or junction, refuses a folder that isn't on this computer (`CheckedPath`), and skips names starting with a dot (`.git`,
  `.env`). A client's regular expression runs on a worker, a line at a time; a file it is too hard for is skipped and counted. At
  most 500 matches are listed, each line cut at 400 bytes.
- A script run by `run_script` can't call `codetools.new_project`: its one Allow doesn't cover a new project in the window. This
  keeps the bar honest, but it isn't a sandbox (see "Not covered" above).

**git (2026-12-28).**
- `git_status`, `git_diff`, `git_log` and `git_blame` are read-only, for the open folder only: a path outside it is refused, not asked
  about, and when the folder is a part of a repository they say nothing of the rest. `path` is in the path table. They run git as the IDE's
  own calls do (§7), so a repository's config can't make a read run a program.
- **`git_commit` reads git's status afresh before it asks**, so the files the user sees are not the ones last noticed by the file
  watcher.
- **`git_commit` asks on every call at every level** (`McpPolicy::alwaysAsks`): it changes history the user shares, and hooks run. The
  bar has the branch, the message and the files, which Output lists in full. If other files would go in by the time of the answer,
  nothing is committed. A file's content may still change between the two.
- No tool fetches, pulls, pushes, discards, or switches branches, and `run_command` refuses those commands: they are the user's.

**Profiles (2026-12-31).**
- `profile_list` and `profile_report` are read-only. They read the profiles kept for the open folder and `.ctprofile` files in it
  (`McpPolicy::resolvesUnder`); any other path is refused, not asked about. `profile` is in the path table.
- **A `.ctprofile` can come from anyone and names any source path it likes.** `profile_report` reads and shows source text only of files in the open
  folder; of others it gives the line as it was compiled and says why.
- **The IDE itself reads a profile's sources from a drive only** (`mayRead`, links followed): a share, device path or relative path counts as missing. Before, opening
  a profile that named `\\server\...` would have sent the user's Windows sign-in to that host.
- Function names, paths and source text are data from files; the tool's description says so to the client.
- **`profile_start` is standard and asks nothing**, as `build_run` and `debug_launch`: together those already build and run the folder's code. It takes a
  target's name only, no path, arguments or environment: it runs what Debug > Profile would, with the user's launch settings and their checks
  (`makeLaunchPlan`). In a folder with nothing to build it is refused, since Debug > Profile would then start the last program of Start Debugging....
  The Claude panel asks once, in the debugger's group.
- It opens no dialog and adds or selects no preset; a build that would mislead is refused with the reason unless `anyway` is set.
- `profile_stop` ends only a recording that `profile_start` began. The commands `profile.start` and `profile.stop` stay the user's.
- Nothing on a host: a folder that is built there is refused, and so is a program for Linux built here.
- There is no `profile_attach`.

**Commands (2026-12-24, feature 38 TM-3).** `terminal_run` runs a command line in the Terminal panel's "Claude" tab. It asks at
every level, full included (`McpPolicy::alwaysAsks`), on the IDE's bar: the whole command, the profile and the folder, with
invisible and look-alike characters written as `<U+XXXX>`. A command too long to show whole is refused, not cut. The panel's
Claude and outside clients get the same question, once. The sidecar's own `Bash`/`PowerShell` stay disallowed.

- **An approval is not containment.** An allowed command can do anything the user can: read and send files, start programs that
  outlive it by other means than its process tree, change what a later command does. What the IDE guarantees is that the text
  shown is the text that runs, in the profile and folder shown.
- **Always allow** is offered only for a *plain* command: a program and its arguments, made of ASCII letters, digits and
  `- _ . / \ : = + *`, with a word in double quotes at most. So no shell control, redirection, variable, `$( )`, backtick or
  newline can be in one, in any profile. Shells, script hosts, built-ins and aliases are never plain (so `-EncodedCommand` isn't),
  nor is a word naming a network path or URL. (`ide/terminal/CommandMatch`.)
- **An entry is one exact command** in one profile: all its words must be the same. There are no prefixes or wildcards, so
  `cmake --build out` allows neither `cmake --build out --target x` nor `cmake --build out & del ...`; those are asked about.
- **It runs without a shell.** The first word must be an `.exe` on this computer, by path or on `PATH`, never one found just
  because it is in the folder. No shell reads the line, so none can read it differently from the check.
- **Where entries live:** `claudeAlwaysAllowCommands` in the folder's private file, never in the project's. One in the shared
  file is ignored. Tools > Options > Claude > Commands lists them, with Remove.
- **What an entry for a build or a test program means:** Claude can change the sources and CMakeLists first, so it runs whatever
  the next build makes. The bar says so. Entries hold for outside clients too.
- **Where it runs:** the open folder, which must be local. If another folder is opened before the user answers, it is refused.
  Built-in profiles only, by full path: a custom profile's command line isn't one the IDE can add a command to safely.
- **The environment** is the IDE's minus the credential variables (`ide-claude-panel-plan.md` §5a), as in the user's tabs.
- **Stopping:** `terminal_cancel`, `timeoutSeconds` and closing the tab end the job object, so the process tree.
  `terminal_cancel` stops only what `terminal_run` started.
- **`view.terminal` is `userOnly`:** `run_command` can't open a shell at any level.
- **Files it changes** are reloaded in open documents and listed in the turn summary. The list is what changed in the folder while
  it ran (`ReadDirectoryChangesExW`), whoever wrote it. `.git` and CMake build folders are left out, so changes there aren't
  listed.

The Claude panel uses the same levels for its own approval prompts (see `ide-claude-panel-plan.md` §5).

**Status (2026-12-15): built.** The levels are `mcp::PolicyLevel` (`include/mcp/policy.h`; `dbg::PolicyLevel` is now the
same type), and the IDE's table is `ide/McpPolicy.cpp`, as above plus: `cmake_target` read-only; `cmake_add/remove_*`,
`open_folder` (with §2's question) and `run_command` standard; an unknown tool full. cppdebug's own table calls
launching and stepping read-only (it means "no memory writes"), so the IDE raises `debug_launch`/`attach`/`open_dump`,
run control, `debug_stop` and the breakpoint tools to standard; cppdebug's levels still apply on top (`debug_execute`
full). A tool the level forbids is left out of `tools/list` and refused in `McpController::call` with the level it
needs. The level comes from the settings file, which the IDE now reads and watches (`docs/ide-plan.md` I-1):
`%APPDATA%\codetools++\settings.json5`, `{ mcp: { policy: "read-only" | "standard" | "full" } }`, default standard, an
unknown value read-only; a change applies without a restart. Commands: `Command::safeForMcp` (`mcpSafe(...)` where
added): build, view, step/break/stop/detach, toggle breakpoint, save. Not safe: exit, close tab, the open dialogs,
debug start/attach/dump, and debug continue (with nothing running it launches the last program). `list_commands`
reports `allowed` per command. Tests: `cppdebug_tests` `McpPolicy.*` (5), `codetools_guitests`
`CodetoolsMcpGui.ThePolicyLevelHidesAndRefusesToolsAndFollowsTheSettingsFile`.

## 4. Smaller items in `PipeServer`

- **Finished client threads are never joined until `stop()`.** `acceptLoop` appends a `std::thread` per connection to
  `clientThreads_`; each bridge session leaves one behind. Fix: each client thread marks itself done (a flag next to
  the thread in the vector); `acceptLoop` joins and removes the done ones before accepting the next client.
- **The per-client line buffer has no limit.** `serveClient` appends to `pending` until it sees `'\n'`. Cap it (for
  example 16 MB, well above the largest `edit_document`); over the cap, answer a JSON-RPC parse error and drop the
  connection.
- **`userPipeName` truncates silently** if `GetUserNameW` fails (empty user part, so every user's IDE gets the same
  name). Fail `start()` instead, or use the user SID string in the name.

**Status (2026-12-15): built.** Client threads set a done flag and `acceptLoop` joins finished ones before the next
client; `PipeServer::kMaxLineBytes` (16 MB) answers `-32700` and drops the client; `userPipeName` returns empty when
the user name can't be read, and `start()`, the IDE and the bridge all refuse an empty name. Tests:
`McpPipe.FinishedClientThreadsAreJoined`, `McpPipe.AnOverlongLineGetsAParseErrorAndIsDropped`.
Review follow-up (2026-12-15): the overlong-line path no longer calls `FlushFileBuffers`, which waits for the client to
read; a client that never read held its thread, and so `stop()`, forever. Now the error write is bounded, then the
server reads and drops input until the client closes, `stop()`, or `kOverlongGraceMs` (1 s), and disconnects. A
client that reads gets the error in that time. `AnOverlongLineGetsAParseErrorAndIsDropped` adds a client that sends an
overlong line and then never reads or closes: it is dropped within the grace time, and `stop()` during the grace
returns at once.

## 5. Visibility (already planned, worth doing with the fixes)

`ide-plan.md` I-M says the status bar shows a connected client and its last call, and Output logs every call. Add to
that: the connecting process's image name and PID (from `GetNamedPipeClientProcessId` on the server side), so the user
can see *what* is driving the IDE.

**Status (2026-12-15): built.** `PipeServer` reads each client's process from the OS (`GetNamedPipeClientProcessId`, image
file name) and its parent (Toolhelp; a parent created after the client is a reused pid and is dropped), since the
client is normally the `codetools_mcp` bridge and the parent is what drives it: `mcp::ClientProcess`, reported through
`setConnectionHandler` and to tool calls by `PipeServer::callingClient()`. The IDE shows it in:
- Output: `mcp: connected #1 claude.exe (pid 12) via codetools_mcp.exe (pid 34)`, `disconnected ...`, and every call as
  `mcp #1: edit_document D:\...` (refusals too).
- The status bar: `MCP: claude.exe connected`, then `MCP (claude.exe): edited foo.cpp` for each call.
- The request bar (§2): "An MCP client, claude.exe (pid 12) via codetools_mcp.exe (pid 34), wants to ...".
- `ide_status`: `mcpClients` (id, process, pid, parent, parentPid).
Nothing the client reports about itself (MCP `clientInfo`) is used. Tests: `cppdebug_tests`
`McpPipe.TheServerKnowsTheClientProcessAndItsParent`; `codetools_guitests`
`CodetoolsMcpGui.ChangingAFileOutsideTheOpenFolderAsksTheUserFirst` checks the bar text, `mcpClients` and the Output
lines. Checked live through `codetools_mcp.exe` (python as the driver).

## 6. Order

1. Server DACL + client verification + tests (§1).
2. Thread reaping, line cap, user-name failure (§4).
3. Policy levels (§3), then the `open_folder` confirmation (§2) on top of them.
4. Client process name in the status bar and Output (§5).

## 7. Opening a folder you don't trust

The checks above cover what a tool is asked to open, and the Designer's controller header (a `\\server` header is never
read). The code itself is a second way out: clang follows a file's `#include` lines and its flags (`-I`, `-include`,
`compile_flags.txt`, `compile_commands.json`), and the explorer's index, the editors and the Designer's binding check parse the
folder's code as soon as it opens. A `\\host\share` path there would make Windows send your NTLM sign-in to that host before
Claude, before any tool call, and before you open a file. Checked 2026-12-28: libclang did open such an `#include`.

Since then `cpptools::LocalFiles` keeps every parse on this computer:

- Flags that name a place elsewhere (`paths::CheckedPath`: a share, a mapped network drive, a device, a link that leads to one)
  are left out, said once each in Output. A folder's own `-ivfsoverlay` is left out too.
- clang gets an overlay (`-ivfsoverlay`) that holds only this computer's drives. An `#include` of `\\server\x.h`, one built by a
  macro, `__has_include` and an `#include` in a header all find no file; nothing is asked of the network.
- Links inside the opened folder that lead away (looked for each time the folder is loaded) are masked in that overlay.
- Ctrl+click and F12 on an `#include` go to the file clang read, so for these they have nowhere to go.

What `LocalFiles` doesn't cover: a link made after the folder was loaded, or reached by its short (8.3) name; links outside the opened
folder; a file you opened from a share yourself (its flags are checked, but its `#include` lines may name any host); and
other programs the IDE runs, such as CMake, the compiler and `bobc`. Tests: `LocalFilesTest.*`.

**git (2026-12-28).** A repository's own `.git/config` and `.gitattributes` can name programs that a plain `git status` runs:
`core.fsmonitor`, hooks, filters, an external diff, `textconv`, a pager. A clone doesn't bring a config with it, but an unpacked archive
or a copied folder does. So `git::Client` has two kinds of call:

- `query()`: what the IDE does by itself, and MCP's reads. It has `-c` for `core.fsmonitor=false`, `core.hooksPath=<an empty folder of
  ours>`, `core.sshCommand=`, `credential.helper=`, `diff.external=`, `core.pager=cat` and `log.showSignature=false`; diffs also have
  `--no-ext-diff --no-textconv`. No protocol is allowed and missing objects aren't fetched, so it asks nothing of the network.
- Filters: `status` and `diff` run a file's `clean` filter, not only `cat-file --filters` its `smudge`. The repository's config files are
  read first, one at a time and from outside it; every filter that names a program is emptied for the call, line ends are made the
  file's own by us, and Output says once that the filters weren't run. **Git > Trust This Folder's Git Settings** (kept in the folder's
  private settings, never in the folder) lets them run. Filters in your own or the computer's config (Git LFS) are yours, and stay on.
- Submodules have a config of their own, so the automatic calls don't look inside them: only whether they are at another commit.
- git isn't run at all for a folder that isn't on this computer, nor when `.git`, a `.git` file, a folder in it, `core.worktree`, an
  included config or borrowed objects (`alternates`) lead off it (`CheckedPath`). Output says why.
- `act()`: what you start (commit, push, pull, fetch, switch, staging), with your normal config: hooks, filters and helpers run.
- `git.exe` is the first on PATH in a local folder that isn't inside the open one. The version is in Output.
- Passwords: git asks `codetools_askpass.exe`, which asks the IDE over a pipe with a random name made for that one command; only a
  process of that command is answered. What is typed isn't logged, isn't in the automation's answers, and no tool can read it.
- SSH keys (`git::sshkeys`, `SshKeyController`): the user's alone, not a tool's or a script's. The private half is never read by us, shown or copied; an
  existing file is never written over. The passphrase goes the same way as a password, never on a command line, and a key that opens
  without it is deleted again. A server that isn't known is refused first and its fingerprint shown; after "They match" ssh is
  given that fingerprint as the answer, so it connects only to a server that has it.
- The repository names a worktree's folder: it is opened only when it is on this computer.

Tests: `GitRepo.*` and `GitMcp.TheIdesOwnCallsNeverRunAProgramTheRepositoryNames`.

So the setting below is still worth having.

The safety net is in Windows: block outgoing NTLM over SMB.

- Windows 11 24H2 and later: `Set-SmbClientConfiguration -BlockNTLM $true` (elevated PowerShell). Servers that still need
  NTLM can be listed in `-BlockNTLMServerExceptionList`.
- Earlier versions, or for all NTLM and not only SMB: the policy "Network security: Restrict NTLM: Outgoing NTLM traffic
  to remote servers" set to "Deny all" (Local Security Policy, Security Options), with exceptions in "Add remote server
  exceptions for NTLM authentication".

Without one of these, open a repository you don't trust only in a VM or a Windows Sandbox.

A folder's own settings never grant anything either. `.codetools/classview.json5` (the class view's relationship rules,
docs/class-view-plan.md §4) only says how member types are classified: it names no file to open, no command, and no
tool permission, and a file that doesn't parse falls back to the built-in rules.

