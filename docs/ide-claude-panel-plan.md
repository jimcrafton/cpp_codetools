# codetools++ IDE: the Claude panel

Status (2026-12-19): C-0 to C-6 done (C-4 and C-5 checked live by the user 2026-12-17; C-6 built and tested
2026-12-19, tried live with the real engine through the IDE's MCP pipe, not yet in the panel by the user). C-7 (slash commands) not started. Replaces the VSIX-specific parts of `integrate-claude-plan.md` (its .NET layer,
VS tool window and VS interop). Its auth notes (§7) and `agent-sdk-optimization.md` still apply.

Goal (user, 2026-12-15): Claude inside the IDE is **first class**, as useful and easy to use as possible. Not a
terminal running a CLI, and not only an outside client of the MCP server: a chat panel that knows what the user is
looking at, edits through the editor, and asks before doing anything that matters.

## 1. What already exists

The hard part of an agent-in-the-IDE is the tool layer, and that is built:
- **The IDE's MCP server** (`ide/McpController`, I-M): documents, edits through the undo stack, commands, Output,
  build, problems, and the `debug_*` set on the IDE's own debugger session.
- **`codetools_mcp.exe`**, the stdio bridge to that server.
- **`build::Process`** (in `cppbuild`): job-object child processes (kill ends the tree), which the sidecar can run under.
- **Settings** (I-1, built: `claude.alwaysAllow` is read there) and **per-folder state** (I-2, built), which the panel's state joins.

So the panel is mostly: a sidecar that runs the Agent SDK, a channel between IDE and sidecar, and the panel UI.

## 2. Architecture

```
codetools.exe (UI thread, run loop)                       sidecar (bundled CPython)
 ├─ ClaudePanelController  <── events ──  SidecarHost ──stdio JSON lines──  claude_panel.py
 │    (dock panel, chat view, approvals)      (reader thread)                 ├─ ClaudeSDKClient (Agent SDK)
 ├─ McpController  <── \\.\pipe\codetools-mcp ── codetools_mcp.exe <─stdio─ ─┤   mcp_servers: {"codetools": bridge}
 └─ editors, build, debugger                                                  └─ can_use_tool -> asks the IDE
```

Decisions proposed:
1. **A sidecar process, not embedded Python.** The Agent SDK is Python or TypeScript, and it runs the Claude Code
   engine as its own child process anyway. A separate process means a hang or crash in the agent never takes the IDE
   down, and the IDE can kill it with a job object. (curvy's embedded pybind11 Python stays the plan for *scripting*,
   `ide-plan.md` "Scripting"; the two don't conflict.)
2. **Bundled, isolated CPython** for the sidecar (python-build-standalone or the same runtime curvy bundles), with
   `claude-agent-sdk` installed into it at build time. No dependence on a system Python.
3. **The agent's tools are the IDE's MCP server**, attached as an external stdio MCP server (`codetools_mcp.exe
   --no-launch`). No second tool implementation. Anything an outside Claude Code can do through MCP, the panel can do,
   and the reverse.
4. **IDE ↔ sidecar channel: the sidecar's stdin/stdout, newline-delimited JSON** (messages in §4). The IDE owns the
   process, so no pipe name or security descriptor is needed.
5. **Edits go through the IDE, never around it.** Claude Code's own file-writing and shell tools (`Edit`, `Write`,
   `MultiEdit`, `NotebookEdit`, `Bash`) are disallowed in the sidecar's options. Every change goes through
   `edit_document`, so it appears in the open editor, joins its undo stack and is visible as it happens. Read-only
   built-ins (`Read`, `Grep`, `Glob`) stay allowed, because they are fast for exploring files that aren't open.
   `WebSearch`/`WebFetch`: allowed, behind the approval rules in §5.

**Verified by the C-0 spike (2026-12-15, `claude-agent-sdk` 0.2.195, `tools/claude_panel/spike.py`):**
- The option names above are right (`ClaudeAgentOptions`). The wheel bundles the engine
  (`_bundled/claude.exe`, ~300 MB). Python 3.10+. **Not used since 2026-12-29:** the panel runs the user's own Claude Code
  (`claude.exe` on PATH, then `~/.local/bin`), in our builds too, and the installer leaves the bundled one out. Older than the SDK's
  own version (`MINIMUM_ENGINE`) is refused before anything is sent, because the billing checks read what the engine reports.
- `can_use_tool(name, input, context)` returns `PermissionResultAllow()` / `PermissionResultDeny(message=...)`. It is
  never consulted for tools in `allowed_tools` (the SDK warns about this), which is how reading skips the card.
- Isolation: `setting_sources=[]` keeps out the user's settings, hooks and CLAUDE.md files, but **not** their claude.ai
  connectors; `extra_args={"strict-mcp-config": None}` is needed too.
- MCP tools are deferred: the model uses ToolSearch first, and once called a tool with `{}` before loading its schema
  (the IDE's argument check answered, and it retried). `edit_document` / `save_document` / `build_run` all worked.
- Streaming text: `StreamEvent.event` with `type == "content_block_delta"` and `delta.type == "text_delta"`.
- Turn end: `ResultMessage` (`session_id`, `num_turns`, `total_cost_usd`, `usage` with cache read/create tokens).
- Auth: with no `ANTHROPIC_API_KEY` the engine used the local Claude Code login. The SDK docs say third-party products
  may not offer claude.ai login without Anthropic's approval: API key for anything shipped (open question 4).
- Found and fixed on the way: Claude Code 2.1.348 sends `_meta` keys like `"claudecode/toolUseId"`. The vendored json5
  parsed quoted keys as identifiers, so every such call failed, and the parse-error reply said `"id":0`
  (`json5::value()` was zero bits, not null), so the client waited forever. Both fixed in
  `3rdparty/newui/3rdparty/json5`; tests in `unittests/test_mcp.cpp`.

## 3. The panel (UI)

A panel in the right dock (newui `DockController`, I-0), so it sits beside the editor, not under it.

- **Conversation view.** Messages stream in as they are written. Markdown with code blocks highlighted by `lex`
  (C++, CMake, JSON5, and bob once `lex` has it). Needs a markdown-to-styled-text renderer in newui; start with
  paragraphs, lists, inline code, code blocks and links, nothing else.
- **Tool calls as compact rows**, collapsed by default: "Edited Workspace.cpp (3 changes)", "Built `codetools`:
  2 errors", "Stopped at Session.cpp:41". Click to expand (arguments and result); click a file row to open it at the
  line.
- **Approval cards** in a card area above the input (§5; decided 2026-12-16, not inline): what Claude wants to do,
  Allow once / Allow for this conversation (only where it applies) / Deny; more than one waiting shows "1 of N".
  Edits are applied live, so they get no card (no diff preview here; the turn summary covers them).
- **Input box** with: Enter to send, Shift+Enter for a newline, Esc or a Stop button to interrupt the turn,
  `@` to mention a file or a symbol (completion from `projectindex`), and attachment chips (§6).
- **Header:** model picker, a new-conversation button, the conversation list for this workspace, and a usage line
  (tokens and, with an API key, cost for this conversation; see `agent-sdk-optimization.md` §6).
- **Status bar:** "Claude: working…" with the current tool, visible even when the panel is hidden. Next to it, always
  shown once the sidecar has started: the account in use ("subscription" or "API key") and the current limit use
  ("5-hour limit 62%"). Clicking either opens the Usage panel.
- **Usage panel** (its own dock panel, `view.claudeUsage`, reachable from the status bar, the View menu and the Claude
  panel header): which login is in use; each rate-limit window the engine reports (five-hour, seven-day, per model),
  how much is used, when it resets; the pay-as-you-go state the engine reports (§5a); this conversation's and this
  IDE session's tokens (input, output, cache read, cache write) and turns; the engine's cost estimate, labelled as an
  estimate at API prices, not a bill.
- **Message log** (`view.claudeLog`): everything that crosses a boundary the IDE can see, newest last, filterable:
  every line between IDE and sidecar (both ways), every SDK message the sidecar receives (system/init, assistant text
  and tool-use blocks, tool results, rate-limit events, the result with usage), every MCP call the IDE serves to the
  agent (tool, arguments, answer), and the sidecar's stderr. What it cannot show, and says so at the top: the raw HTTP
  between the engine and Anthropic (the SDK does not expose it). Saved per conversation with the transcript.
- **Context view** (a tab in the Usage panel, refreshed after each turn and on request): `get_context_usage()`, the
  same breakdown as Claude Code's `/context`: total tokens of the window, by category (system prompt, tools, MCP
  tools each with their tokens and whether loaded, memory files, messages), the auto-compact threshold; plus the
  exact text the IDE added to the system prompt and the attachments of each prompt (§6).

Entry points elsewhere in the IDE, each starting or continuing a conversation with the context attached:
- Editor context menu on a selection: **Ask Claude**, **Explain**, **Fix**.
- Problems list: **Fix with Claude** on a problem (attaches the problem and the lines around it). **Built 2026-12-17**:
  a button over the list and Claude > Fix Selected Problem. The prompt (claudepanel::ProblemPrompt) has the problem, the
  compiler's notes and 8 lines each side from the editor's text, unsaved edits included; all of it shows in the
  conversation. Lines are attached only from local files under the open folder (§5b's rule); otherwise just the location.
- Debugger, when stopped on an exception or breakpoint: **Ask Claude why** (attaches the stop reason, the stack and
  the locals of the selected frame).
- Build failure: **Fix build errors** (attaches the first 10 errors, 3 lines each side). **Built 2026-12-17**, beside it.
- Designer: **Ask Claude** on the selected controls (attaches the `.newui` subtree as JSON5). Designer tools for
  Claude come later (§8, C-6).

## 4. IDE ↔ sidecar messages

One JSON object per line. The IDE sends:

| Message | Fields |
|---|---|
| `start` | `conversationId` (new or existing), `resumeSessionId?`, `model`, `cwd` (open folder), `policy` (§5) |
| `prompt` | `conversationId`, `text`, `attachments[]` (§6) |
| `interrupt` | `conversationId` |
| `approval` | `requestId`, `decision` (`allow` / `allowSession` / `deny`), `message?` (why, for a deny), `policy` (what decided it, for the log: a rule, "allowed for this conversation", the user's answer, "turn stopped"; the sidecar ignores it) |
| `pathCheck` | `requestId`, `folder`, `paths[]`: per path `path`, `kind` (`paths::kindName`), `local`, `underFolder` (§5b); answered by `SidecarHost` itself |
| `shutdown` | — |

The sidecar sends:

| Message | Fields |
|---|---|
| `ready` | `sdkVersion` |
| `delta` | `conversationId`, `text` (streamed assistant text) |
| `message` | `conversationId`, the completed assistant message (text blocks and tool-use blocks) |
| `tool` | `conversationId`, `toolUseId`, `name`, `input`, then a second `tool` with `result` (summarized, §7) |
| `approve` | `requestId`, `tool`, `input`, `summary` (one line for the card), `outsideFolder` (a Read/Grep/Glob path outside the open folder, §5b) |
| `approvalTimedOut` | `requestId` (no answer within the approval timeout: denied) |
| `checkPath` | `requestId`, `paths[]` (absolute; §5b) |
| `pathDenied` | `tool`, `text` (a path that is not local: denied without asking, §5b) |
| `started` | `conversationId` (the engine is connected) |
| `turnFinished` | `conversationId`, `stopReason` (`completed`, `user`, `limit`, `paid`, `paidOffer`, `error`, ...): the turn is over |
| `refused` | `reason`, `text` (a `prompt` or `start` the sidecar would not take) |
| `paidOfferRefused` | `raw` (§5a rule 5; acts as a limit) |
| `turnEnd` | `conversationId`, `sessionId`, `usage` (input, output, cache read/write tokens, cost if known), `stopReason` |
| `error` | `conversationId?`, `text` |
| `rateLimit` | `status`, `window`, `resetsAt`, `utilization`, `overageStatus`, `raw` (every rate-limit event) |
| `limitReached` | `window`, `resetsAt`, `raw` (§5a rule 3; prompts refused until `limitCleared`) |
| `paidUsageDetected` | `raw` (§5a rule 4; prompts refused until the sidecar restarts) |
| `context` | `usage`: `get_context_usage()` as is, or `error` (no conversation, or the engine failed); always `systemAppend` (what the IDE added to the system prompt). After each turn, and on `contextRequest` |
| `log` | `direction`, `kind`, `data`: every SDK message as JSON, for the message log |
| `account` | `auth` (`login` or `apiKey`), what the engine's init reports about it |

The IDE also sends `limitCleared` and `contextRequest`.

`SidecarHost` (in the IDE) reads lines on its own thread and posts each event to the UI run loop, as `DebugController`
does with snapshots. The UI never blocks on the sidecar.

## 5. Permissions

The sidecar's `can_use_tool` callback sends `approve` and waits for the IDE's `approval`. Rules, checked in the IDE (so
they're one place, shared with the MCP policy levels in `ide-mcp-security.md` §3):

| Kind | Default |
|---|---|
| Reading without a file argument: `list_*`, `ide_status`, `read_output`, `build_status`/`build_output`, `list_problems`, debugger inspection | allowed, no card |
| Built-in `Read`/`Grep`/`Glob`, and the IDE tools that read the file they name (`read_document`, `open_document`, `debug_source`) | by path, §5b: under the open folder allowed; elsewhere on this computer asked; anything else denied unasked. (Until 2026-12-16 the IDE's two were pre-approved, so a file outside the folder opened unasked.) |
| Any other built-in engine tool, or a tool of another MCP server | denied without asking |
| Editing an open or openable document (`edit_document`) | **allowed, applied live**, one undo step per edit, listed in the turn summary (below). Setting: *ask before each edit* |
| `save_document` | allowed (the user sees the edits already; saving is what a build needs) |
| Build, configure, run tests, debug launch, run-control | **ask once per conversation** ("Allow for this conversation") |
| `run_command` | ask, unless the command is marked safe for MCP |
| `open_folder`, `close_document` with unsaved changes, `debug_execute`, memory writes | ask every time |
| Web search / fetch | ask once per conversation |
| Anything outside the open folder | ask every time |

**Ask once, not twice (C-3).** Some panel tools are also guarded by the IDE's own MCP gate (`ide-mcp-security.md` §2):
`open_folder`, edits or saves outside the open folder, `close_document` discarding edits, `debug_attach`. A call from
the panel must not raise both the panel's approval card and the IDE's question bar. **Decided (user, 2026-12-15),
provisionally until tried in C-3:** the IDE's bar asks for these (it already knows the real target and is shared with
outside clients); the panel passes them through `can_use_tool` without a card and shows "waiting for your answer in
the IDE". Revisit after the user has used it; the alternative is the panel's card asking and the IDE skipping its bar
for panel calls, which would need its own review (a new way past the IDE's check).

## 5b. Built-in file tools: the path gate

The engine's built-in `Read`, `Grep` and `Glob` read files directly, not through the IDE. They are the only built-ins
the engine gets (the SDK's `tools` option), and none is pre-approved. A `PreToolUse` hook (2026-12-17) checks every call
before the engine's own decision, because the engine allows a path it finds inside the folder without `can_use_tool`. The
hook refuses, or has the engine ask (then `can_use_tool` checks again and raises the card), or has no opinion (under the
folder). It is registered with `on_failure="block"`: a hook that fails refuses the call, and an engine too old for that
does not start.
- The sidecar collects every path the call would read: `Read.file_path`, `Grep.path`, `Glob.path` (no path: the
  open folder), and the fixed part of a `Glob.pattern` before its first wildcard (an absolute, `\\server` or `../`
  pattern otherwise escapes `path`). Relative paths are made absolute against the open folder.
- It sends `checkPath`; `SidecarHost` answers `pathCheck` on its reader thread with `paths::CheckedPath` (links read,
  never followed onto a network) and `paths::isUnder` against the IDE's open folder: one classifier, the C++ one,
  shared with the MCP gate. No answer within 10 s, or an answer that misses a path: denied.
- Every path local and under the open folder: allowed, no card.
- Local but outside the folder: the approval card, marked "outside the open folder". *Allow for this conversation*
  covers those exact paths, never the tool.
- A share, network drive, device, URL or relative path: denied without asking, with the reason (`pathDenied`). A
  `\\host` path would make Windows send the user's NTLM sign-in to that host.
- Tests: Python (each case with a fake `pathCheck`), host (`checkPath` answers, and `paths::setTouchObserver` shows a
  `\\127.0.0.1` path is never touched), GUI (the fake sidecar's `readShare` scenario; the IDE's
  `--record-path-touches` file has no share path).

**Links inside the folder (measured 2026-12-17).** The real sidecar and engine, on a folder holding a junction `link` to
a local folder outside it; a stub stood in for the IDE's MCP server:
- Glob and Grep do **not** go through the junction when they walk: `**/*`, `**/secret.txt`, `*/secret.txt`, `l*k/*` and
  `link/*`, and Grep with no path, with `**/*.txt`, `l*k/**` or `link/**`, returned nothing from behind it. So folders
  with links are not refused and not scanned for.
- A `file_path` or `path` that goes through the link (Read of `link\secret.txt`, Glob or Grep with `path` = `link`) or
  names an outside folder, and an absolute Glob pattern to one, did reach the gate, and was asked about as outside.
- Calls inside the folder never sent `checkPath` (Read of a file in it, Glob and Grep with no path, the link patterns
  above): the engine decided alone. **Fixed the same day by the hook**; measured again, every call is checked first, an
  outside path raises one card, and a `\\127.0.0.1` path is refused.
- Found on the way: the engine expands `~` to the home folder, which the check took for a name in the open folder, so
  such a read was allowed with no card. `tool_paths` now expands it, and trims spaces around a path.
- Not tested: symbolic links (making one needs admin rights or Developer Mode here) and links to a share. The hook
  runs before the engine's permission decision, but whether the engine touches a path even earlier (checking its input)
  is not known. Measure again when the pinned engine changes.

**Turn summary and undo (built 2026-12-16).** `McpController::setEditObserver` reports every `edit_document` and
`cmake_*` edit with the calling pid, its text before and after; `ClaudeController` keeps those from its own sidecar's
pid (no turn id needed: the pid says it is the panel's) as the turn's files, text before the first edit and after the
last. At the end of the turn a row above the input says "Changed N files: a.cpp, b.h" with **Undo this turn**, which
puts each file's exact text back in its editor as one undoable edit, unsaved (mixed line ends come back as they were). A file whose text is no longer
what Claude left is skipped and named ("changed since"). Only the last turn is undoable: the next prompt or a new
conversation drops it. Each changed file is also a row in the conversation, "Changed a.cpp · +3 -1", that expands to
its diff (claudepanel::TextDiff, Myers, 3 context lines, unchanged runs folded, 400 lines shown per file; newui
DiffAdded/DiffRemovedBackground roles); its name opens the file at the first change.

**Always allow (2026-12-16, borrowed from ollama-cli).** An ask-once group (build, debug) card has a fourth button,
*Always allow*, that writes `claude: { alwaysAllow: "build, debug" }` into the user's settings file (lex's
`json5::setValue`, which edits that one value in place and keeps comments and layout). Only from the user's settings,
never the project's; never offered for paths, commands or tools asked every time. Taking it out of the file takes
effect at once (the settings watcher).
Since 2026-12-17 the button writes to the open folder's private state instead (`claudeAlwaysAllow` in
`%LOCALAPPDATA%\codetools\workspaces\<key>\private.json5`, ide-plan.md I-2), so it counts for that folder only; taking the
group out of that file asks again at once. `claude.alwaysAllow` in the settings file still works, for every folder, but the
IDE no longer writes it. The same key in a folder's `.codetools\` is ignored.

**Tool rows and the tool log (2026-12-16, from ollama-cli).** A finished tool row shows its time and "denied" or
"failed". Every call is also appended to a JSON-lines file a day under `%LOCALAPPDATA%\codetools\claude-tool-log`
(`--claude-tool-log` in tests): time, conversation, tool, arguments (strings over 200 characters as length + FNV-1a
hash), outcome, seconds, and the policy that allowed or denied it. Kept 30 days; Claude Log has a "Tool log folder"
button. Under the input, a meter shows the context in use after each turn ("41k / 200k tokens (21%)").

**Loop limit (built 2026-12-16).** `max_turns` per prompt from the user's settings, `claude.maxTurns` (default 40,
1-500), sent in `start`. A turn that ends with stopReason `maxTurns` gets a note in the conversation and a row above
the input, "Stopped at the step limit (40)." with **Continue**, which sends "Continue where you stopped." as the next
prompt. The engine's step limit covers tool calls too (each tool round is a step), so no separate tool-call limit.

## 5a. Billing and limits (user, 2026-12-15: a hard requirement)

The user has pay-as-you-go ("usage credits") turned off and must **never** be billed by accident. When a usage limit is
hit, the panel stops. Facts (Help Center, 2026-12-15): with usage credits off, a limit blocks; with them on, requests
switch to pay-as-you-go with no prompt; an `ANTHROPIC_API_KEY` in the environment makes Claude Code bill that API
account instead of the subscription. The Agent SDK is not named in those articles; it runs the same engine and login.

Rules, all in C-1 (sidecar and `SidecarHost`), each with a test:
1. **Credentials are chosen by the IDE, never inherited.** The sidecar's environment is built from scratch out of an
   allowlist, not the IDE's environment minus a list: `SystemRoot`, `windir`, `PATH`, `TEMP`, `TMP`, `USERPROFILE`,
   `APPDATA`, `LOCALAPPDATA`, `HOMEDRIVE`, `HOMEPATH`, `ComSpec`, `PATHEXT`, `NUMBER_OF_PROCESSORS`,
   `PROCESSOR_ARCHITECTURE`, the proxy variables (`HTTP_PROXY`, `HTTPS_PROXY`, `NO_PROXY`) and `CLAUDE_CONFIG_DIR`,
   plus the panel's own (`PYTHONUTF8`, `PYTHONDONTWRITEBYTECODE`). So no variable that selects credentials or a billed
   provider (`ANTHROPIC_API_KEY`, `ANTHROPIC_AUTH_TOKEN`, `CLAUDE_CODE_OAUTH_TOKEN`, `ANTHROPIC_BASE_URL`,
   `CLAUDE_CODE_USE_*`, `AWS_*`, `GOOGLE_APPLICATION_CREDENTIALS`, `ANTHROPIC_VERTEX_*`, ...), and none added by a
   future engine, can reach it. Only the panel's own API-key setting (empty by default) adds a key, with
   `CODETOOLS_PANEL_API_KEY_CHOSEN=1`. Default: the user's Claude Code login. (Checked 2026-12-15: the engine starts
   with only these.)
2. **The sidecar re-checks** its own environment at start and refuses to run (an `error` the panel shows) if any of
   those is set without `CODETOOLS_PANEL_API_KEY_CHOSEN=1` from the IDE.
3. **A limit ends the turn.** A rate-limit event with `status == "rejected"`, an API error with status 429 or a
   rate-limit / billing error text, or a result whose error says so: the sidecar interrupts the turn, sends
   `limitReached` (window, reset time, the raw event) and refuses `prompt` until the IDE sends `limitCleared`
   (after the reset time, or the user's "Try again"). No automatic retry, ever.
4. **Any sign of paid usage stops everything at once.** A rate-limit event with `rate_limit_type == "overage"`, or an
   `overage_status` of `allowed`/`allowed_warning` while the main window is `rejected`, or anything else the engine
   reports as using credits: the sidecar interrupts the turn immediately and sends `paidUsageDetected` with the raw
   event. The panel then refuses all prompts for the rest of the IDE session (restart to clear) and says why.
   This is a backstop: it can only react after the engine reports, so the request that triggered it may already be
   billed. The real guarantee is the account setting, and the panel says that too.
5. **Nothing in the panel accepts paid usage.** No button, setting or default continues past a limit onto credits or
   API billing. Any engine prompt offering that (Claude Code's "continue with API credits") is answered "no" and
   reported. If a pay-as-you-go option is ever added it is a separate project with its own review: off by default,
   per occurrence, a modal in the warning colours stating that money will be charged and at what rates, no default
   button, and never remembered.

**Tests that simulate every billing case** (user, 2026-12-15: limits and the pay-as-you-go question must be testable
without a real account hitting them):
- *Sidecar (Python unittest, fake SDK client):* the fake client yields scripted messages. Cases: `allowed_warning`;
  `rejected` five-hour and weekly (turn interrupted, `limitReached`, next `prompt` refused, `limitCleared` lets it
  through); an API 429 / rate-limit result with no rate-limit event; `rate_limit_type == "overage"` and
  `overage_status: allowed` while `rejected` (interrupt, `paidUsageDetected`, every later prompt refused); overage
  merely available (`overage_status: allowed`, window `allowed`: reported, not stopped); an engine prompt or
  elicitation offering to continue on paid usage (answered no, reported); a credential variable in the environment
  without the IDE's marker (refuses to start).
- *Host (C++ gtest, fake sidecar exe):* a scripted fake sidecar emits the same messages over the real line protocol;
  `SidecarHost` decodes them, keeps the refused/stopped state, and refuses to send `prompt` itself while stopped
  (both sides enforce it). The environment it builds for the sidecar has none of the credential variables (test sets
  them in its own environment first).
- *GUI (codetools_guitests):* codetools started with `--claude-sidecar <fake sidecar> --claude-script <scenario>`.
  Scenarios: limit reached (the panel switches to the limit scheme, input disabled, banner text and reset time,
  status bar item), paid usage detected (stopped banner stays, prompts refused until restart), pay-as-you-go
  available (red line), the engine's paid-usage offer (refused, logged; no button appears anywhere). The pixel
  check compares the panel's header colour against the theme's error role.

**Every error condition is tested** (user, 2026-12-15: "really solidly tested for every possible error
condition"). Each row is a named test; a failure always ends the turn with a visible message, never a silent hang,
and never a retry that could spend usage.

| Condition | Expected | Test level |
|---|---|---|
| Python or `claude_panel.py` missing | `SidecarHost` start fails with the path in the message; panel shows "Claude is not installed in this build" | host |
| Sidecar exits before `ready` / never sends `ready` (timeout) | start fails, process killed, reason shown | host |
| Sidecar crashes mid-turn | turn ends with "Claude stopped unexpectedly (exit code N)", last stderr lines in the log; restarted on the next prompt only | host |
| Crash loop (3 exits within 60 s) | no more restarts until the user asks; says so | host |
| Malformed line, non-object JSON, unknown `type`, missing fields, invalid UTF-8 | logged, ignored, counted; the session continues | host, sidecar |
| Line over 16 MB | dropped with a log entry (same cap as MCP) | host |
| Writing to the sidecar fails (pipe closed) | treated as a crash | host |
| `prompt` while a turn is running | refused by the host (one turn at a time) | host |
| `prompt` while limit-stopped or paid-usage-stopped | refused by both host and sidecar | host, sidecar |
| `interrupt` with no turn / twice | harmless | sidecar |
| Approval never answered | the sidecar's request times out (default 10 min) as a deny; the turn goes on | sidecar |
| Approval answered for an unknown `requestId` | ignored, logged | sidecar |
| IDE closes during a turn | `shutdown`, then the job object kills the tree after 3 s | host |
| SDK raises (CLI not found, process error, JSON decode error) | `error` with the exception text; the turn ends | sidecar |
| Not logged in / invalid API key / 401 | `error` "not signed in", with how to sign in; no retry | sidecar |
| Network error / 5xx / overloaded (529) | `error` with the status; the turn ends; no automatic retry beyond the engine's own | sidecar |
| Rate limit, overage, paid-usage offer | §5a rules | sidecar, host, GUI |
| `max_turns` reached | `turnEnd` with that stop reason; panel says so and offers Continue (C-3) | sidecar |
| MCP bridge cannot connect (IDE pipe gone) | init reports `failed`; the sidecar sends `error` "the IDE's tools are not available" and ends the turn rather than let the model improvise | sidecar |
| Credential variable set without the IDE marker | sidecar refuses to start | sidecar, host |

**Account usage (personal use only).** The Usage panel's "Refresh from account" calls `GET /api/oauth/usage`, which
is undocumented and authenticated with Claude Code's own login token (read from `.credentials.json`, never written
or refreshed). It is for the author's personal use only and must never be in a build shipped to others. The panel
must work without it: the engine's rate-limit events (rules 3 to 5) stay the main source, and every stop above
works with the account call absent or failing. The token is sent only in that request's header; no log line, Output
line, error text or panel text ever holds it (tested).

**How a limit looks** (must be impossible to miss):
- The whole Claude panel switches to its **limit scheme**: header, conversation background tint and input area in the
  theme's error colours (`UIColorRole` names, no hex), the input disabled.
- A banner across the top, large text: "Claude usage limit reached. Nothing more is being sent." Below it: which limit
  (five-hour / weekly / model), when it resets (local time and "in 2 h 10 min"), "This panel never continues on paid
  usage." and a "Show details" link to the raw event in the message log.
- The status bar item turns the same colour and reads "Claude: limit reached, resets 15:40".
- For `paidUsageDetected` the scheme is the same but the banner reads "STOPPED: the engine reported pay-as-you-go
  usage. Check Settings > Usage on claude.ai (usage credits should be off)." and stays until the IDE restarts.
- Approaching a limit (`allowed_warning`): an amber line under the header, "Claude: 85% of the 5-hour limit used".
- If any event reports `overage_status` `allowed`/`allowed_warning` (pay-as-you-go is available on the account) while
  nothing is billed yet: a red line under the header that stays, "Your account reports pay-as-you-go is ON: a limit
  would not stop Claude Code outside this panel. This panel still stops." Whether the engine reports this for an
  account with credits off is unknown; the message log keeps the raw events so we can see.

## 6. Context

Context is **attached, visible and removable**, never hidden in the system prompt (keeps the prompt cache stable,
`agent-sdk-optimization.md` §3).

Attached automatically to each prompt, as chips the user can remove before sending:
- the active document's path, caret line, and selection (the selected text when it's under ~200 lines);
- the problems of the active document (first 20);
- when the debugger is stopped: the stop reason and location.

Attached on request: `@file`, `@symbol` (its declaration and definition ranges from `projectindex`), a dragged
problem, a debugger frame, a build log excerpt, a Designer selection.

Fixed (cached) system prompt content: what codetools is, that edits must go through `edit_document`, the workspace's
conventions file if one exists (the repo's `CLAUDE.md`, read once per conversation), and the policy summary.

## 7. Keeping tool results small

The panel's agent shares the MCP tools with outside clients, so savings help both (`agent-sdk-optimization.md` §1):
- `edit_document` answers with the changed range and the new version only, not the text.
- `build_run` already answers with the first problems; keep that, and leave the full log to `build_output`.
- `read_document` already takes `startLine`/`endLine`, so Claude can read part of a large file.
- Debugger results stay compact unless `verbose` (already planned in `debugger-plan.md` §8).

## 8. Phases

| Phase | Deliverable | Exit test |
|---|---|---|
| C-0 Spike | A Python script using the Agent SDK with `codetools_mcp.exe` as its MCP server, run from a console against a running IDE: open a file, edit it, build. Confirms option names and auth (§2 verify list). | The edit appears in the IDE's editor and Ctrl+Z undoes it. |
| C-1 Sidecar and channel | Bundled CPython + SDK in the build output; `claude_panel.py`; `SidecarHost` (process under a job object, line protocol, restart on crash); **all of §5a's rules** (environment scrub, limit and paid-usage stops) with the `rateLimit`/`limitReached`/`paidUsageDetected`/`context`/`log` messages. | Unit tests on the protocol with a fake sidecar, including a fake `rejected` and a fake overage event; Python tests of the sidecar's guards; a live round trip prints streamed text in Output. |
| C-2 Panel | Right-dock panel: streaming conversation, markdown and code blocks, tool rows, Stop, new conversation; the limit scheme and banners (§5a); the status-bar items; the Usage panel with the context view; the message log. | GUI test: send a prompt, see streamed text, stop a turn; a fake limit turns the panel to the limit scheme and disables input. |
| C-3 Permissions and turn undo | `can_use_tool` → approval cards; the rules in §5; turn summary with diffs; Undo this turn; loop limit + Continue. **Done 2026-12-16.** | GUI test: a build asks once; Undo this turn restores two edited files. **Both pass.** |
| C-4 Context | Automatic chips, `@file`/`@symbol`, and the entry points in §3 (selection, problem, debugger stop, build failure). | "Fix with Claude" on a compile error produces an edit at that line. **Done (2026-12-17; checked live by the user).** Automatic chips (document, selection, problems, debugger stop; 8 KB a chip, 32 KB in all, cuts marked) in one `<ide-context>` block in the user message, shown as a collapsed Context row; `@file`/`@symbol` completion (only files under the folder); editor menu Ask/Explain/Fix, Debug panel "Ask Claude why"; send-at-once entry points wait in the input during a turn; the folder's CLAUDE.md (16 KB cap) in the system prompt with a note, `setting_sources` still `[]`. Unit tests (chip builder, @-completion) and 5 GUI tests; the exit test still passes. |
| C-5 Sessions and usage | Conversations listed per workspace, resumed by SDK session id; usage line; model picker. | Close and reopen the IDE; the conversation resumes. **Done (2026-12-17; checked live by the user).** One JSON file per conversation in `%LOCALAPPDATA%\codetools\workspaces\<key>\conversations\` (never `.codetools\`); the last one reopens on start and folder switch, shown but started only by a prompt (`resume` with the stored session id); an expired session stays readable with "Continue in a new conversation" (summary chip); list (newest first), rename, delete (also the engine's transcript when the pinned SDK finds it, else the confirmation says so); "Allow for this conversation" not restored; model picker from `claude.models` (applies next turn via `set_model`, stored per conversation); usage totals kept across restarts (header line and Usage panel). Unit tests (store, blocks JSON, usage), Python tests, 5 GUI tests. |
| C-6 Designer | MCP tools for the Designer's model (selection, add controls, set properties, wire delegates through the existing codegen planners). Supersedes `integrate-claude-plan.md` §5's tool list. | "Add an OK and Cancel button bottom right" edits the open `.newui` as undoable steps. **Done (2026-12-19; GUI exit test passes; live try below).** `designer_state` (tree, non-default properties, selection, controller, delegates; capped), `designer_classes` (Toolbox, a class's properties/enums/defaults/delegates, layout note), `designer_edit` (add/set/delete/move/bounds/arrange/select as one undo step "Claude: <description>", all or nothing, answers added names and changed line ranges), `designer_wire`, `designer_create_controller` (through `wireDelegate`/`createController`, file-change rules on the header). Components addressed by unique name, else a `parent/child` path (`#i` for unnamed). Values are .newui json5 checked against the reflected type (enum errors list the names). DesignerEditor implements `documentText`/`replaceDocumentText`, so the turn summary diffs the `.newui` and "Undo this turn" restores it; `edit_document` refuses a `.newui` open in the Designer. Designer context menu "Ask Claude" adds a selection chip. Ctrl+Y redoes in the Designer. newui: `ObjectReader::readExisting`; a RootView no longer takes mouse capture when a handler's modal loop (a context menu) already ate the button-up (the next click went to the Designer). Unit tests (10 DesignerScript, MCP, policy, approvals, row text, chip) and 3 GUI tests. Live try (real engine, panel's system prompt, through `codetools_mcp`): "Add an OK and Cancel button bottom right" took designer_state, designer_classes, then one designer_edit (two Buttons, AnchorLayoutParams Right+Bottom, margins 20/108, 80x28), right first time; "wire OK to close the dialog" wired `okButton.onClick` to `onOkButtonClick` but left the body a TODO: it could not find how a RootController closes its window (no tool shows the controller's base API). Fixed from the try: a call without `path` uses the only open Designer tab when the active tab is another file (reading the header had activated it); an add's `layoutParams` replace the new-control defaults (stray margins and a 120x24 desired size were left). Follow-ups (after d16475d): every controller header path (wiring, create, verify, open handler, the tools) is a `paths::CheckedPath`; one not on this computer is never read or touched: the Designer shows it as a problem, the tools refuse with the gate's reason, `designer_create_controller`'s `header` is in the path-argument table. `designer_state` has `controllerApi`: the controller's base classes with their public and protected methods, from projectindex when it holds every base (the index now keeps access and signatures, format 9), else a libclang parse of the header with its compile flags (off the UI thread, cached). Live retry ("wire OK to close the dialog", newui headers resolved through `compile_flags.txt`): Claude read the API (RootController, Controller, Component), saw only `view()` leads toward closing, tried to read `RootView.h` outside the folder (the IDE asked; nobody answered in the headless run) and left the body a TODO again. Open: the classes the listed methods return (RootView, then Frame) are one step further; listing those too, or letting the user allow reading the framework's headers, would likely close the gap. Later follow-ups (28b4908 and after): the controller is an ordinary component of the root view (an entry of its `components`, a `newui::ComponentProxy` at design time when the Designer doesn't have the class; descriptors are `"<name>@<Class>.<method>"`), with no `controller:` key of its own. Its header is found from its class: the file the Designer created it in, else the IDE's index (`cpptools::classDefinitionFile`: the exact qualified name, else the only class of that short name, else the one under the `.newui`'s folder, closest first; explicit specializations are not counted as a second class; else nothing), else `<Class>.h` beside the document. Which component is the controller: the one recorded delegates name, else a RootController, else the only component of an application class; when several could be it there is none, and a Designer problem names them. A file in the old format (top-level `controller: { class, header }`, `"this@Class.method"`) is converted when the Designer opens it, as one undoable step (the component added, descriptors renamed, the key removed with `json5::removeValue`), with a status-bar note, leaving the file modified. newui's run-time loader reads neither form: a view's `delegates` are skipped outside design mode, and the controller's generated `internal_init` wires the handlers. The Designer's save and Source view keep the file's comments and layout (`lex::json5::rewriteAs`: the newly written document laid onto the last text read, applied or saved; unchanged values keep their text, members are matched by key, array elements by `type`/`name` or content, comments move with their member). |
| C-7 Slash commands | Typing `/` at the start of the input opens a completion list, like `@`. Two kinds, marked in the list: **IDE commands**, handled by the panel and never sent to the engine, so they cost nothing: `/new`, `/model <name>`, `/usage`, `/clear` (empties the view only), `/rename <title>`, `/help`; and **engine commands**, passed through as the prompt text, listed from what the pinned engine reports when it connects (`get_server_info()` commands / the init message's `slash_commands`), never a hard-coded list. Until a conversation has connected, only the IDE commands are offered, with a note that the engine's appear once it starts. `setting_sources` stays `[]`, so the user's own custom commands are not loaded (open question: offer them from `~/.claude/commands` and the folder's `.claude/commands`, read by the IDE and shown as text first). An engine command that spends usage (`/compact`) goes through the same refusals as a prompt (limit, paid usage, turn running); an engine command bound to the terminal (`terminal_slash_commands`) is not offered. | Unit tests: the `/` query and filtering, IDE commands parsed with their arguments, terminal-only commands left out. GUI tests with the fake sidecar: `/model haiku` changes the picker and sends nothing; `/new` starts a new conversation; the list shows the fake's engine commands once connected; `/compact` is sent as typed and refused while a limit holds. **Not started.** |
| C-8 Run tools | Running built programs and tests (GUI suites included) through IDE tools: §10. Claude's general shell is the terminal panel's `terminal_run` (`feature-roadmap.md` feature 38, TM-3), which comes first. | §10.5. **Proposed 2026-12-22, not started.** |
| C-9 Images | Paste (and drop) screenshots into the input; they go to the engine as image blocks: §11. | §11.6. **Proposed 2026-12-22, not started.** |
| C-10 Usage panel design | The Usage and Context tabs as glanceable views (limit bars, billing pill, token table, one stacked bar for the context window, collapsible lists) instead of text: §12. | §12.5. **Proposed 2026-12-22, not started.** |
| C-11 Pending queue | Send while Claude works: messages wait in a Pending section and go when the turn completes; Edit / Remove / Send now: §13. | §13.4. **Proposed 2026-12-22, not started.** |
| C-12 Text size | The panel's text matches the UI font by default; a Small / Normal / Large drop-down in the header, font settings, an Options page, Ctrl+= / - / 0: §14. | §14. **Proposed 2026-12-22, not started.** |
| C-13 Tables and width | Markdown tables drawn as aligned text grids instead of raw pipes; panel rows that fit the dock instead of being clipped: §15. | §15. **Seen 2026-12-22, not started.** |

## 9. Open questions

1. Where conversations are stored: with the workspace state (`ide-plan.md` open question 2) or in one per-user folder.
2. Default for edits: apply live (proposed) or ask first. Live is faster and still undoable; asking is safer for
   large refactors. Possibly: live for edits under N lines, ask above that.
3. Whether a conversation can span folders (today the MCP tools follow the IDE's open folder).
4. Auth for distribution (API key vs the user's own login): `integrate-claude-plan.md` §7. Recheck Anthropic's terms
   before shipping to anyone else.
5. Whether outside Claude Code (through `.mcp.json`) and the panel may drive the same IDE at once. Proposed: yes, but
   the status bar shows which client did what, and edits carry the client's name in the undo history.
6. **How Claude shows in the IDE (user, 2026-12-17; for later).** Make a complete UI mockup comparing different ways to
   integrate it, before adding many more entry points: the panel and buttons of today against, for example, actions in
   the editor at the line, in the Problems rows, or in a command bar, and where the prompt, the edit and the approval
   show in each. The same for the errors listing itself (Problems panel): flat, grouped by file or by cause, notes under
   their error. Tracker CP-08 and CP-09.

## 10. Running programs and tests (C-8, proposed 2026-12-22)

**Why.** Asked to "run gui tests", the panel's Claude could build but not run anything: it has no shell, and no IDE
tool runs a built program except `debug_launch`. A long gtest suite under the debugger works, but it is clumsy: the
output has to be polled through `debug_output`, it can't easily be saved to a log, and it isn't what the user asked
for. The user then asked what the IDE needs to support this.

### 10.1 What blocks it today (all on purpose)

| Where | What |
|---|---|
| `tools/claude_panel/claude_panel.py` | `BUILTIN_TOOLS` (the SDK's `tools` option) is only `Read`/`Grep`/`Glob`; `DISALLOWED_TOOLS` names `Bash`, `BashOutput`, `KillShell`. `PowerShell` is in neither list, so the engine never gets it, and `can_use_tool` denies any name it doesn't know ("This IDE does not let Claude use X."). |
| `src/claudepanel/approvals.cpp` | `Approvals::decide`: a tool without the `mcp__codetools__` prefix → `Rule::Deny`. |
| `ide/RunController.h` | F5 / Ctrl+F5 run programs, but "MCP cannot run them": `run.start` is not a command MCP may run. |
| §2 decision 5 | Edits go through the IDE, never around it. A shell can write files, so it would get around that rule. |

### 10.2 Proposal: IDE tools that run built programs, not a shell

Don't turn on `Bash` or `PowerShell`. Add MCP tools on the IDE's side, in the same style as `build_*`:

- **`run_program {target, args?, cwd?, timeoutSeconds?, wait?}`**: runs a target **of the selected preset by name**,
  never a path. Only targets of type `executable` qualify (what `build_presets` lists), and its artifact must exist.
  `cwd` must be under the open folder (default: the artifact's folder). The program runs as a `build::Process`, so it
  sits in a job object and cancelling or closing the IDE ends the whole tree. Its stdout/stderr go to a new **Tests**
  tab of the Output panel (or the Program tab) and to a log file under the build folder.
  The answer: exit code, seconds, the last 40 lines and the log path. For a gtest program (`kind: test`) it also
  gives the parsed summary: passed, failed and skipped counts and the names of the failed tests with their first
  failure line.
- **`run_status {waitSeconds?}`**, **`run_output {maxLines?, grep?}`**, **`run_cancel`**: the same pattern as
  `build_status` / `build_output` / `build_cancel`, for runs longer than one tool call (a GUI suite takes minutes).
- `args` is passed as a list (`["--gtest_filter=Codetools*"]`) and quoted by the IDE, never handed to a command
  interpreter. No redirection, no pipes, no `cmd /c`.
- One run at a time. A second `run_program` while one is running is refused with the running one's name.

Why tools and not a shell: a target name can be checked, and a command line can't (§5b's path gate has nothing to
classify in it). File edits still only go through `edit_document`. Outside MCP clients get the same tools.

**Claude's shell: the terminal panel (feature 38 in `feature-roadmap.md`, decided 2026-12-22).** For everything these
tools don't cover, Claude gets a shell through the IDE's terminal panel, not the engine's built-in `Bash`/`PowerShell`,
which stay disallowed. `terminal_run` runs a command in a terminal tab marked "Claude", in view and stoppable, asked
every time unless the user always allows exactly that command in this folder (`ide-mcp-security.md`, "Commands"). Order: the
terminal panel (TM-0 to TM-2), then `terminal_run` (TM-3), then C-8. The terminal alone already covers "run gui tests"; C-8
adds the structured gtest summary and ask-once runs by target name.

**Built (TM-3, 2026-12-24).** In the panel:
- `Approvals::decide` allows `terminal_run`, `terminal_output` and `terminal_cancel`: the IDE's bar asks, so there is no second
  card. While it asks, the panel shows "waiting for your answer".
- Files a command changed are listed when it ends ("Changed by a command (Undo this turn leaves these): ...") and counted in the
  turn's row. Undo this turn is offered only when Claude also edited through the IDE, and never touches those files.
- `terminal_run` waits up to 60 s, then answers `running: true`; `terminal_output {waitSeconds}` follows it. One command at a time.

### 10.3 Permissions

- `Approvals::decide`: `run_program` → `Rule::AskOnce` in a new group `kRunGroup` ("run"). `run_status`,
  `run_output` → `Allow`. `run_cancel` → `Allow` (it only stops what was started).
- `Approvals::action` "run `<target>`", `Approvals::scope` "Covers running this folder's built programs and tests".
  `setAlwaysAllowed` accepts `run`, so *Always allow* works per folder (`claudeAlwaysAllow` in private.json5).
- `ide/McpPolicy.cpp`: `run_program` / `run_cancel` in `standardTools()`, `run_status` / `run_output` in
  `readOnlyTools()`.
- `claude_panel.py`: no change. MCP tools already reach `can_use_tool`, and `run_status` / `run_output` may join
  `READ_ONLY_TOOLS` so they skip the card. `Bash` stays in `DISALLOWED_TOOLS`. Keep the Python test that asserts it.

### 10.4 GUI tests specifically

GUI suites (`guitest_tests`, `codetools_guitests`) need more than a plain run:
- **They take the real mouse and keyboard.** The `run_program` card for a target under `guitest/` (or marked
  `interactive` in the launch settings) says so: "This moves your mouse and types. Don't touch the computer until it
  ends." The status bar shows "Claude: running GUI tests" with a Cancel button. `GuiDriver` already stops when it sees
  input that isn't its own, so a run the user interrupts fails cleanly.
- **The IDE must stay out of the foreground.** While such a run is going, the IDE doesn't raise itself, flash or
  show cards that take focus. A run is either finished or cancelled before the next approval card can show.
- **The running IDE is one of the artifacts.** `codetools_guitests` depends on `codetools`. When the IDE runs from
  the build folder being built, linking fails with LNK1104 on `codetools.exe` (seen 2026-12-22). `build_run` should
  check up front whether the target (or a dependency) writes the running IDE's own image. If so, it should refuse
  with a clear reason ("this would replace the running codetools.exe; build into another preset") instead of
  starting a build that can only fail. The tests themselves launch `CODETOOLS_EXE` as new instances, which is fine.
  Practical setup: run the IDE from `ninja-release` and keep the GUI suites in `laptop-ninja-release` or another
  folder, or have the build copy `codetools.exe` aside for the IDE to run from.

### 10.5 Phase

| Phase | Deliverable | Exit test |
|---|---|---|
| C-8 Run tools | `run_program` / `run_status` / `run_output` / `run_cancel` (McpTools, McpController, a run service that shares `build::Process` with RunController); the Tests output tab and log; gtest summary parsing; the `run` approval group; McpPolicy levels; the GUI-run warning and no focus steal; `build_run` refusing to overwrite the running IDE. | Unit tests: approvals (`run` group, Always allow), the gtest summary parser (pass, fail, skip, crash mid-run), argument quoting, refusals (unknown target, non-executable, `cwd` outside the folder, second run). GUI test with the fake sidecar: a `run_program` on a tiny gtest fixture asks once, shows its output in the Tests tab, and answers with "2 passed, 1 failed: Fixture.Fails"; Cancel ends the tree. Python test: `Bash` still disallowed. |

## 11. Images in prompts (C-9, proposed 2026-12-22)

**Why (user, 2026-12-22).** Some views don't follow Windows 11's dark mode, and the user wanted to show Claude a
screenshot. The input takes text only. (Until this is built, a screenshot saved under the open folder works: the
built-in `Read` shows images to the model.)

### 11.1 Input

- **Ctrl+V** in the input: when the clipboard holds an image (`newui::ClipboardManager::getImage`, CF_DIB) and no
  text, the image becomes an attachment and nothing is typed. When it holds both (some apps put both), text wins, and
  **Ctrl+Shift+V** takes the image. A file list (CF_HDROP) of `.png`/`.jpg`/`.gif`/`.webp` files under 20 MB each
  attaches those files.
- **Drop** image files, or a bitmap, on the input: the same.
- Each image is a chip like the context chips, with a thumbnail (48 px high), its size and an estimated token cost:
  "Image 1 · 1280×720 · ~1.2k tokens". × removes it; a click shows it full size in a popup.
- Limits: **5 images per prompt**; more are refused with a note in the input-note line.

### 11.2 Preparing the image (`claudepanel::ImageAttachment`, plain data, unit-tested)

- Decoded into a `BLImage`; scaled down (bilinear, Blend2D) so the long edge is at most **1568 px** and the area at
  most 1.15 megapixels, which is what the model sees anyway. Sending more only costs upload time.
- Encoded as **PNG** (Blend2D's codec); a photo-like image whose PNG is over 1 MB goes as JPEG quality 85 instead.
  Over 5 MB after that (the API's per-image limit): refused, with the reason.
- The token estimate is `width × height / 750`, the documented rule, shown on the chip and counted in the context meter
  after the turn (the engine's real figure replaces it).
- Pixels only: the clipboard's other formats, file names and EXIF data are not sent.

### 11.3 Protocol

- `prompt` gains `images[]`: `{mediaType, data}` with `data` base64. The text, chips block included, stays in `text`.
- `SidecarHost::prompt(conversationId, text, images)`; `Message` gains an array-of-objects field. A line may now be
  a few MB: check the reader's line limit on both sides.
- Sidecar `on_prompt`: no images, `client.query(text)` as today. With images, `client.query(stream)` where the stream
  yields one user message whose `content` is the image blocks
  (`{"type": "image", "source": {"type": "base64", "media_type": ..., "data": ...}}`), then the text block. The pinned
  SDK (`ClaudeSDKClient.query`, an `AsyncIterable` of message dicts) supports this as is. Python tests with the fake
  client: the blocks, their order, and that a prompt without images is unchanged.
- **Logs must not carry the pixels.** `handle_line` logs every IDE message, and the IDE's message log keeps every line.
  Both replace each image's `data` with `"<image/png, 183 KB, sha256 1a2b...>"` before logging. The tool log is not
  affected (images are not tool arguments).

### 11.4 Conversation view and storage

- The user block shows the images as thumbnails under the text, and a click opens one full size. `Conversation` gets an
  image part in user blocks.
- Kept with the conversation: each image as a PNG file in the conversation's folder in
  `%LOCALAPPDATA%\codetools\workspaces\<key>\conversations\` (never `.codetools\`), named by its sha256; the
  conversation JSON refers to it by name. Deleting the conversation deletes them. A resumed conversation needs nothing
  more: the engine's own transcript already has the images.
- "Continue in a new conversation" (summary chip) names the images ("[image 1280×720]") but doesn't send them again.

### 11.5 Billing and limits

No new rule: a prompt with images goes through `SidecarHost::prompt` and §5a's refusals like any other. The chip's token
estimate is there so a large screenshot isn't a surprise against the five-hour limit.

### 11.6 Phase

| Phase | Deliverable | Exit test |
|---|---|---|
| C-9 Images | Ctrl+V / Ctrl+Shift+V / drop into the input; image chips with thumbnail, size, token estimate; `ImageAttachment` (scale, PNG/JPEG, limits); `prompt.images[]` through `SidecarHost` and the sidecar's message stream; redacted logs; thumbnails in the user block; images kept with the conversation. | Unit tests: `ImageAttachment` (scaling bounds, PNG vs JPEG choice, 5 MB refusal, token estimate), the prompt line with images, log redaction (IDE and Python). Python tests: content blocks and order, no-image prompt unchanged. GUI test with the fake sidecar: put a bitmap on the clipboard, Ctrl+V shows one chip, Send makes the fake receive one image block of the right size, and the user block shows a thumbnail; a sixth image is refused. |

**Building it (decided 2026-12-22: later the same day).** The IDE in use runs from
`out\ninja\laptop-ninja-release\codetools.exe`, so that preset can't relink `codetools` while it is open (LNK1104). Order:
`ImageAttachment`, the protocol, the sidecar and log redaction first (libraries, unit and Python tests, no IDE relink).
Then the panel and controller, built and GUI-tested either in another preset (`laptop-ninja-debug`) or after closing
the IDE.

## 12. The Usage panel, redesigned (C-10, proposed 2026-12-22)

**Why (user, 2026-12-22).** Both tabs of the Claude Usage panel are one block of text each (`UsageTracker::report()`,
`ContextTracker::report()` in a read-only `TextControl`). Everything is there, but nothing reads at a glance: how close
am I to a limit, is anything billed, what fills the context. Goal: the answer to each of those in one look, details
one click away.

### 12.1 Principles

- **One glance per question.** Each tab opens with the answer as a big number and a bar, then the details below it.
- **Colour means state, never decoration:** normal, warning (from 75%, or the account's `warning`), critical (from
  90%, `critical`, or `rejected`). Every colour also has a word or an icon (not colour alone).
- **Every colour from a role, re-read on a theme change** (the dark-mode findings in `ide-plan.md`, IDE-08): no colour
  is kept from when the view was built.
- **The text report stays:** a "Copy as text" button copies `report()` (handy for bug reports), and the unit tests of
  `report()` stay as they are.
- **Compact numbers in the summary, exact ones in tooltips:** "3.8M", tooltip "3,812,455 tokens".

### 12.2 Usage tab

```
┌──────────────────────────────────────────────────────────────────────┐
│ [Subscription]  [✓ Usage credits off: nothing is billed]   ⟳ 11:43  │  status strip
├──────────────────────────────────────────────────────────────────────┤
│ PLAN LIMITS                                                          │
│ Current session (5-hour)                                        2%   │
│ ▕█░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░▏ resets in 3h 27m (3:10 pm)  │
│ Weekly, all models                                             59%   │
│ ▕██████████████████████░░░░░░░░░░░░░░░▏ resets in 2d 13h (Thu 1 am) │
│ Weekly, Fable                                                   0%   │
│ ▕░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░▏ resets in 2d 13h (Thu 1 am) │
├──────────────────────────────────────────────────────────────────────┤
│ TOKENS               This conversation        This IDE session       │
│ Turns                        8                      23               │
│ Input (new)               3.8M                    9.1M               │
│ Output                   30.2k                   88.0k               │
│ Cache read / write   3.6M / 190k             8.7M / 420k            │
│ ▕██████████████████▒▒░▏  read ▒ write ░ new  (stacked, per column)   │
│ Cost at API prices   ~$4.10                 ~$11.80   covered by plan│
├──────────────────────────────────────────────────────────────────────┤
│ THIS WEEK BY PRODUCT   ▕████████████▒▒▒▒▏ Claude Code 76% · Chats 24%│
├──────────────────────────────────────────────────────────────────────┤
│ ▸ Reported by Claude during turns (2)                    collapsed   │
└──────────────────────────────────────────────────────────────────────┘
```

- **Status strip:**
  - The account is a pill: "Subscription", or "API key" in warning colours (billed to that account).
  - The usage-credits pill is ✓ "off: nothing is billed", or ⚠ "ON: use past the limits can be billed" in error
    colours.
  - Then the last refresh time, and Refresh as an icon button.
  - Older than 10 minutes: the time turns muted and says "11:43 (stale)".
  - A failed refresh is a warning row under the strip, with the reason and the time.
- **Plan limits:** one row per `AccountUsage::Limit`: its label and the percent large and right-aligned; a full-width
  bar in the row's state colour; the reset as a countdown and a clock time. When the account has not been read, the
  rows come from the engine's windows instead, marked "as Claude reported at 14:05".
- **Tokens:** a two-column table (conversation, IDE session). Under each column, a thin stacked bar shows how much
  input was cache read, cache write and new, which shows at a glance whether caching works. The cost line is muted,
  with "covered by plan" on a subscription.
- **This week by product:** one stacked bar with a legend; hidden when the account doesn't give it.
- **Reported during turns:** the engine's raw windows, collapsed (a disclosure row), for when they differ from the
  account's report.
- Narrow panel (under 360 px): the token table becomes two stacked blocks; bars keep the full width.

### 12.3 Context tab

```
┌──────────────────────────────────────────────────────────────────────┐
│ 129k of 400k tokens (32%)        claude-opus-5-5 · read 11:42  ⟳    │
│ ▕███▓▓▓▓▒▒░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░░┆▒▒▒▒▏                  │
│                                               └ auto-compact at 360k │
│ ■ System prompt 9.1k  ■ Tools 31k  ■ MCP tools 12k  ■ Memory 2.4k   │
│ ■ Messages 74k        □ Free 231k  ▨ Held for auto-compact 40k      │
├──────────────────────────────────────────────────────────────────────┤
│ ▾ MCP tools (52 · 12k)                                               │
│   codetools / class_edit         2.1k ▕██████▏                       │
│   codetools / designer_edit      1.4k ▕████▏                         │
│   codetools / build_run          0.3k ▕█▏            deferred        │
│   … 40 more                                                          │
│ ▸ System prompt sections (6 · 9.1k)                                  │
│ ▸ Built-in tools (3 · 31k)                                           │
│ ▸ Memory files (1 · 2.4k)                                            │
│ ▸ Messages                                                           │
├──────────────────────────────────────────────────────────────────────┤
│ ▸ Added by the IDE to the system prompt (1.9k characters)            │
│ ▸ Attachments of the last prompt: main.cpp:12, 2 problems, 1 image   │
└──────────────────────────────────────────────────────────────────────┘
```

- **Headline:** used / window and percent, large, in the state colour (warning from 75%, critical from 90%, the same
  thresholds as the panel's meter, `ClaudePanel::kNearFull` / `kFull`). Model and read time beside it, muted.
  "(the last conversation; a new one has started)" when `fromEarlierConversation_`.
- **One stacked bar for the whole window:** a segment per category, in the categories' order (system prompt, tools, MCP
  tools, memory, messages), then free space, then the auto-compact reserve hatched. A tick marks the auto-compact
  threshold. Hovering over a segment shows the name, tokens and percent. A click opens that category's list below.
- **Legend** under the bar: a swatch, a name and tokens per category; it wraps on a narrow panel.
- **Lists:** one disclosure section per list (`categories`, `systemPromptSections`, `systemTools`,
  `deferredBuiltinTools`, `mcpTools`, `memoryFiles`, `agents`). The header has the count and total. Rows are largest
  first, with name, tokens, a small bar scaled to the largest row, and state chips ("deferred", "not loaded",
  the source). The biggest list (usually MCP tools) is open, the rest closed. Over `kMaxListed`: "… N more", which
  expands.
- **The IDE's additions:** the system-prompt append, collapsed, in the code font when opened. The last prompt's
  attachments (chips, and images once C-9 lands), as a line of chips.
- No breakdown yet, or an error: one empty-state block in the middle ("No context reported yet: it comes after each
  turn, or press Refresh during a conversation"), the error in warning colours above the last good breakdown.

### 12.4 Building it

- **Data first, plain and tested:** `UsageTracker::summary(now)` → `UsageSummary` and `ContextTracker::summary()` →
  `ContextSummary`, plain structs (rows, percents, states, countdown text, compact numbers). `report()` is rewritten
  on top of them, so the text and the views can't disagree. Unit tests: thresholds and states, countdowns, compact
  number format, the stale rule, list sorting and the "N more" cut, a missing or odd field from the engine.
- **The trackers become models:** `UsageTracker` and `ContextTracker` derive from `newui::Model` and fire `onChanged`
  (CLAUDE.md: a class whose state views show is a model), owned by `ClaudeController`. The views `connect` to them.
- **Views** (each `newui::SubView`, loaded from `.newui` as its own child, owned by the view it sits in):
  - `UsageView` and `ContextView`, one per tab, in `claudeusage.newui`. They replace the two `TextControl`s and the
    `usageText_` / `contextText_` pointers in `ClaudeController`.
  - Single meters (the limits, the per-row bars): newui's existing `Progress`, whose fill states map to ours: `Normal`,
    `Paused` (warning) and `Error` (critical). Check that `ThemedProgressBarFillStyle` reads well in dark mode; it fakes
    the native look. The auto-compact tick is the one thing `Progress` lacks; see `StackedBar` below.
  - `ContextView`'s lists are a newui `TableView` or a light row view: whichever handles 50 rows with a bar column
    better (measure).
- **`StackedBar`: a new view class, written to move into newui (user, 2026-12-22).** Nothing in newui draws a
  proportional, segmented bar. Several planned features need one, so it is written for newui from the start, kept in
  cpp_codetools until it has proved itself, then moved:
  - **What it is:** a horizontal (or vertical) bar of segments in proportion to their values against a capacity.
    Segments can be filled with a colour or hatched (a reserve, padding). There is empty space up to the capacity, and
    markers (a tick and a short label at a value). Hovering over a segment shows a tooltip (label, value, percent).
    Clicking a segment fires `onSegmentClicked`. An optional legend row underneath wraps on a narrow width.
    Value text is formatted by a function the owner provides (tokens, bytes, ms).
  - **Data:** `StackedBarModel : newui::Model`, with segments `{label, value, colour index or role, hatched}`, the
    capacity and the markers. It fires `onChanged`, and the view `connect`s to it. A view can share a model with
    others (a legend elsewhere, a table).
  - **newui-ready from the first commit:**
    - It depends only on newui: no `claudepanel` or `ide` types, and newui's naming and comment style.
    - `// @reflect`, so `.newui` files and the Designer's Toolbox can use it.
    - It paints with Blend2D, draws no native theme parts, and takes colours from roles, re-read on a theme change.
    - Its segments show through `View::automationItems`, for GUI tests.
    - Unit tests through `TestOwner`: proportions, rounding so the segments always fill the bar exactly, zero and
      overflowing values, hit testing, markers outside the capacity.
  - **Where it lives meanwhile:** `src/uikit/` (a small static library, namespace `uikit`), not in `ide/`, so it can
    be moved without editing its code. The class view, the Designer and the editors can also use it from there.
  - **When it moves:** once a second feature uses it unchanged. The likely second users, in roadmap order:
    - feature 12, the class layout view: member bytes, with padding hatched
    - feature 13, the code-bloat view: size per function or template
    - feature 5, build-time insight: time per file or phase
  - **How it moves:**
    - `include/newui/stackedbar.h` and `src/stackedbar.cpp` on newui's `cpptools` branch.
    - A `stackedbar1` example, and its tests moved into `newui_tests`.
    - The `src/uikit` copy deleted, and the namespace changed in one commit.
  - **Timing:** wait until lane 2 (the newui branch merge, `feature-roadmap.md` "Parallel work") has landed. Every
    commit on newui's `cpptools` branch before then makes that merge harder.
  - `Progress` gets markers by the same route: if `StackedBar`'s marker code proves out, a small `Progress::markers`
    goes into newui with the move.
- **Colour roles:** newui's `UIColorRole` is a fixed enum, and roles belong in newui, but adding them now collides
  with lane 2.
  - **Until the move:** `StackedBar` takes a palette (a list of colours for light and dark) from its owner. The IDE
    supplies one, picked to stay apart in light and dark and for common colour blindness, and re-supplies it on a
    theme change.
  - **With the move:** newui gains `SuccessText`, `SuccessBackground` (for "nothing is billed") and `Chart1`…`Chart6`,
    with light and dark defaults that can be overridden like the other app roles. The palette parameter then defaults
    to those roles.
  - Until then, "nothing is billed" uses `MutedText` and a ✓ icon, not a new role.
- **Theme:** both views rebuild their colours on newui's theme change (`UIColorManager::notifyThemeChanged`). That
  depends on the IDE actually sending it, which IDE-08's fix provides.

### 12.5 Phase

| Phase | Deliverable | Exit test |
|---|---|---|
| C-10 Usage panel design | `UsageSummary` / `ContextSummary` and `report()` on top of them; trackers as models; `uikit::StackedBar` + `StackedBarModel` (newui-ready, §12.4) with an IDE palette; `Progress` for the single meters; `UsageView`, `ContextView` in `claudeusage.newui`; Copy as text. Moving `StackedBar` and adding the colour roles to newui is a later step: after lane 2, once a second feature uses it. | Unit tests (summaries as above; `report()` unchanged for the same input; `StackedBar` proportions, exact fill, hit testing, markers, through `TestOwner`). GUI tests with the fake sidecar: a 93% limit shows its bar in the critical state with "resets in"; credits ON shows the error pill; a context reply shows one segment per category whose widths match the tokens (automation items), clicking the MCP segment opens its list; switching the theme changes the bar colours. Checked in light and dark by the user. |

## 13. Sending while Claude works: the pending queue (C-11, proposed 2026-12-22)

**Why (user, 2026-12-22).** During a turn, Send is off. Enter leaves the text in the input with the note "A turn is
running, so this waits in the input box: press Enter when it ends" (`ClaudeController::kBusyNote`, `sendTyped`). So the
user has to watch for the turn's end and press Enter again, and can't type the next thought without it sitting in the
way. Claude Code's CLI lets you send at any time: the message goes into a queue shown under the conversation and is
delivered when Claude can take it.

### 13.1 Behaviour

- **Send and Enter are always on** while a turn runs (unless a limit or paid-usage stop holds: §5a refusals still
  apply). The text leaves the input, which is free for the next message.
- **A "Pending" section** sits between the conversation and the input, one row per queued message, and is hidden when
  the queue is empty.
  - Each row shows its text (the first two lines, the full text in a tooltip) and its chips summarised
    ("main.cpp:12, 1 image").
  - Each row has **Edit** (puts it back in the input and removes it from the queue), **Remove**, and **Send now**
    (see 13.2).
  - The section's header reads "Pending (2): sent when Claude finishes".
- **Delivery after the turn (default):** when `turnFinished` arrives with `completed`, the queued messages are sent as
  **one** prompt, joined by blank lines, in the order typed, each keeping its own chips. One prompt, not one each:
  one turn instead of N, and the model sees them together as the CLI does. They then show in the conversation as one
  user block.
- **A turn that doesn't complete keeps the queue:**
  - This covers a stop by the user (Stop or Esc), the step limit, a usage limit, a paid-usage stop and an error.
  - Nothing is sent by itself after a stop, so a queued message never undoes a Stop. The header changes to
    "Pending (2): Claude stopped. Send / Clear".
  - Esc on an empty input with a turn running stops the turn, as today. Esc never clears the queue; only its Clear
    button does.
- **Up arrow** in an empty input takes back the last pending message for editing (the CLI's gesture).
- **Chips are taken at send time,** not at delivery: the automatic chips (document, selection, problems, debugger stop)
  describe what the user was looking at when they wrote it. A chip that is out of date by delivery is still sent; the
  Context row says when it was taken.
- **Approval cards** while messages are pending: unchanged. The queue never answers a card.
- **Switching conversations or New conversation** with a queue asks: "Send the 2 pending messages first / Move them
  to the new conversation / Discard".
- **Closing the IDE:** pending messages are kept with the conversation (C-5 store) and shown again, not sent, on
  reopen.
- **Entry points** that send at once (Fix with Claude, Ask Claude why, Fix build errors): during a turn they join the
  queue instead of waiting in the input (today's C-4 behaviour), with their chips.

### 13.2 "Send now": steering a running turn (spike first)

The CLI can also put a message into the turn that is running: it reaches the model at the next step (after the
current tool call), so the user can correct course without stopping. Whether the pinned SDK and engine do this:
`ClaudeSDKClient.query()` writes a user message into the engine's input stream at any time, but what the engine does
with one that arrives mid-turn (inject at the next step, or hold it until the turn ends) is not documented. **Spike:**
with the real engine, send a second `query()` during a long tool call and see where it lands in the transcript and
whether `receive_response()` still ends once.
- If it is injected: **Send now** on a pending row sends it at once (the sidecar allows a `prompt` with `steer: true`
  during a turn; `SidecarHost`'s `turn_` rule lets that one through). The row moves into the conversation, marked
  "sent during the turn".
- If not: **Send now** is "Stop and send": interrupts the turn, then sends the queue at once. The button says that.
- Either way, the default stays "after the turn"; steering is a choice per message, never automatic.

### 13.3 Where it lives

- `claudepanel::PendingQueue : newui::Model` (owned by `ClaudeController`): the messages (text, chips, time taken),
  add / edit / remove / take all, and the joined prompt. Pure logic, unit-tested. It is the one place prompts wait:
  `pendingPrompt_` (the prompt kept until the engine has started) becomes its first entry.
- The Pending section: a `newui::SubView` in `claudepanel.newui`, owned by the panel's input area, connected to the
  model. `ClaudePanel`'s `setBusy` no longer disables Send; `kBusyNote` goes.
- Stored with the conversation (C-5): the queue's entries in the conversation JSON.

### 13.4 Phase

| Phase | Deliverable | Exit test |
|---|---|---|
| C-11 Pending queue | `PendingQueue` model; Send always on; the Pending section with Edit / Remove / Send now; delivery as one prompt on `completed`, kept on any other stop; Up arrow; queue in the conversation store; entry points queue; the §13.2 spike and its Send-now variant. | Unit tests: queue order, joining, edit and remove, chips kept per entry, the stop rules (completed sends; user, maxTurns, limit, error keep), store round trip. GUI tests with the fake sidecar: during a scripted long turn, type and Enter twice, see two pending rows and an empty input; the turn completes and the fake receives one prompt with both texts in order; a turn stopped by the user keeps both rows and sends nothing; Edit puts a row back in the input. |

## 14. The panel's text size and font (C-12, proposed 2026-12-22)

**Why (user, 2026-12-22).** The conversation and input text are a different size from the rest of the UI, and there
is no way to change it. Cause: `ClaudePanel::applyStyles` sets no base font. It only takes the code font's *family*
from Fonts and Colors ("All languages"). The conversation and input `TextControl`s therefore get newui's `TextControl`
default, not the system UI font (`FontManager::getSystemFont(SystemUIFont::Message)`) that the panel's labels,
buttons and the rest of the IDE use.

**Behaviour:**
- **Default: match the UI.** Text uses the system UI font's family and size, and code (inline code, code blocks, tool
  details, diffs) uses the Fonts and Colors family at the same size. That alone fixes the mismatch.
- **Settings** (the user settings file, live through the settings watcher like `claude.maxTurns`):
  - `claude.font.family` and `claude.font.size` in points. Empty means the UI font.
  - `claude.codeFont.family`: empty means Fonts and Colors' All languages family, which is today's behaviour.
  - Code follows the text size unless `claude.codeFont.size` is set.
- **In the Options dialog:** a "Claude panel" page with the two font pickers (family and size), a sample, and "Use
  the UI font".
- **A text-size drop-down in the panel's header (user, 2026-12-22)**, beside the model picker, so switching is one
  click. Its choices:
  - **Small:** 90% of the UI size.
  - **Normal:** the UI size, the same as the rest of the IDE. This is the default.
  - **Large:** 125% of the UI size.
  - It sets `claude.textSize` (`small` / `normal` / `large`) in the user settings, not per folder. A hand-edited
    `claude.textSize` or `claude.font.size` changes the drop-down at once.
  - When `claude.font.size` is set in the settings, the drop-down shows a fourth entry, "Custom (11 pt)", selected.
    Picking Small, Normal or Large clears `claude.font.size`.
  - It is compact: an "Aa" icon with the current choice in its tooltip, so the header doesn't get wider (§15.2).
- **Keys** step through the same choices: Ctrl+= and Ctrl+mouse wheel up go one size larger, Ctrl+- and wheel down one
  size smaller, Ctrl+0 back to Normal. The new size shows briefly in the panel's input-note line ("Text: Large"). No
  free zoom percentage: three named sizes are easier to come back to.
- **The input box uses the same font as the conversation,** so what you type looks like what is shown when it's sent.
- **The chips, the approval card, the pending rows (C-11) and the header stay the UI font:** they are controls, not
  reading text. They follow the system's text scaling, as the other controls do.
- **Headings** keep their bold, and code blocks keep their padding: everything scales from the one base size. No style
  sets its own absolute size, so a zoom can't leave one behind.
- A change re-runs `applyStyles` and keeps the scroll position on the same block (the text above it re-wraps).

**Where:**
- `ClaudePanel::applyStyles` gets the base font and size: `claude.font.size` if set, else the UI font's size times
  the text-size factor (0.9, 1.0 or 1.25). It sets that on the stylesheet's default style and the input's, and the
  code styles get the code family at that size.
- The drop-down is a `newui::DropDownList` in `claudepanel.newui`'s header, next to `modelPicker_`.
- The settings keys go in `Settings`, the Options page in the IDE's options. The size keys go on the panel's
  `onKeyDownFirst` (beside the completion keys) and on the conversation's wheel handler.

| Phase | Deliverable | Exit test |
|---|---|---|
| C-12 Text size | UI font by default; the Small / Normal / Large drop-down in the header (and Custom when `claude.font.size` is set); `claude.textSize` / `claude.font.*` / `claude.codeFont.*` settings; Options page; Ctrl+= / - / 0 and Ctrl+wheel stepping through the sizes; input matches conversation; live re-style keeping the scroll position. | Unit test: the font resolution (`claude.font.size`, else UI size × the factor; code family fallbacks; an unknown `claude.textSize` reads as Normal). GUI tests: with no settings the conversation's font size equals a Label's (automation); picking Large gives 1.25 × and survives a restart; Ctrl+- from Normal gives Small, Ctrl+0 gives Normal; editing `claude.font.size` in the settings file changes the open panel at once. Checked by the user beside the rest of the UI. |

Seen in the user's screenshot `Screenshot 2026-12-22 115331.png` (light mode): the conversation text is visibly smaller
than the Explorer's tree text and the menus.

## 15. Markdown tables, and the clipped right edge (C-13, seen 2026-12-22)

From the same screenshot (`Screenshot 2026-12-22 115331.png`, in the user's Pictures\Screenshots).

### 15.1 Tables show as raw pipes

Claude's replies use Markdown tables often; the panel shows them as written (`| NP-1 Add Target | Executable, … |`),
which is hard to read. newui's `Markdown::render` (`markdown.h`) supports a subset chosen for chat (paragraphs,
headings, lists, quotes, rules, fenced code, inline styles, links), and tables are not in it.

**Proposal:** render a GFM table (a header row, a `|---|` delimiter row with `:` alignment, body rows) as a **text
grid**, the way Claude Code's CLI does. It goes into the same `TextControl` as everything else, so selection, copy and
search keep working:
- Drawn in the code font with box-drawing rules (`┌─┬─┐ │ ├─┼─┤ └─┴─┘`) and the header row bold. Columns are aligned
  as the delimiter row says.
- **Width:** the table is laid out for the conversation's width in characters at the current font (C-12). When it
  doesn't fit, the widest columns are wrapped inside their cells, longest first, down to a minimum of 12 characters.
  Only if it still doesn't fit is it shown as a list of rows instead: one block per row, "Header: value" lines.
- Inline styles inside cells (code, bold, links) keep their ranges.
- While a reply streams, a table is drawn when its delimiter row arrives, and redrawn as rows come in (an unclosed
  table runs to the end, like an unclosed fence).
- Copy gives back the original Markdown table text, not the box drawing (a "copy as" mapping, like code blocks).
- A resize or zoom re-lays the tables out.

**Where:**
- The parsing (cells, alignment, inline spans) is a pure addition to newui's `Markdown`: `Rendered::tables` with each
  table's cells and its range in the text. It's unit-tested in newui.
- The width-dependent layout lives in `claudepanel::Conversation`, which knows the width.
- Timing: the `Markdown` change is in newui, so it waits for lane 2 (the newui branch merge), or is a small, separate
  commit agreed with that merge.
- Meanwhile, `Conversation` can detect table blocks itself and show them as a code block (monospace, as written), which
  at least aligns the pipes. A one-day stopgap.

### 15.2 The panel's content is wider than its dock

At the dock's width in the screenshot, the right edge is cut off: "New conversatio…" in the header, "Undo this tur…" in
the turn row, the chip's × button, and the input's right side. The panel's rows don't shrink below their content's
desired width, and the dock clips them.
- **Each row lays out to the dock's width:**
  - Labels elide with "…" (the account line, the conversation title).
  - Fixed buttons keep their size and are never clipped.
  - A row that can't fit its buttons wraps them to a second line (the header) or turns them into icon buttons with
    tooltips (Usage, New conversation).
- **Minimum width:** the dock gets the panel's real minimum (the widest row that can't shrink), so a splitter can't make
  it narrower than what still works.
- Check `claudepanel.newui`'s FlexLayout weights. A fixed `desiredSize` width on a row's child is the usual cause.

| Phase | Deliverable | Exit test |
|---|---|---|
| C-13 Tables and width | Markdown tables as text grids (newui `Markdown` parses, `Conversation` lays out, wraps, falls back to rows; copy gives the Markdown); the stopgap first; panel rows that fit the dock, with eliding and a real minimum width. | Unit tests: table parsing (alignment, escaped pipes, ragged rows, a table while streaming), layout at several widths (fits, wraps, falls back to rows), copy mapping. GUI tests: a fake reply with a 3-column table shows box rules and aligned columns; at 300 px the header and turn rows show every button whole (automation bounds inside the panel). |
