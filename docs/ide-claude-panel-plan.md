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
  (`_bundled/claude.exe`, ~300 MB), so nothing is needed on PATH. Python 3.10+.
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
every time (or a per-folder Always-allow list of command prefixes). Files a command changes are reloaded and listed in
the turn summary. Order: the terminal panel (TM-0 to TM-2), then `terminal_run` (TM-3), then C-8. The terminal alone
already covers "run gui tests"; C-8 adds the structured gtest summary and ask-once runs by target name.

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
