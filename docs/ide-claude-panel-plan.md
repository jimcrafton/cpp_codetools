# codetools++ IDE: the Claude panel

Status (2026-12-15): planning only. Replaces the VSIX-specific parts of `integrate-claude-plan.md` (its .NET layer,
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
- **Settings** (I-1) and **session restore** (I-2), planned, which the panel's state joins.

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

**[Verify against the current Agent SDK docs before building]:** the option names (`mcp_servers`, `allowed_tools`,
`disallowed_tools`, `can_use_tool`, `include_partial_messages`, `resume`, `max_turns`), whether the Python package
bundles the Claude Code engine or needs it on PATH, and how auth is picked up.

## 3. The panel (UI)

A panel in the right dock (newui `DockController`, I-0), so it sits beside the editor, not under it.

- **Conversation view.** Messages stream in as they are written. Markdown with code blocks highlighted by `lex`
  (C++, CMake, JSON5, and bob once `lex` has it). Needs a markdown-to-styled-text renderer in newui; start with
  paragraphs, lists, inline code, code blocks and links, nothing else.
- **Tool calls as compact rows**, collapsed by default: "Edited Workspace.cpp (3 changes)", "Built `codetools`:
  2 errors", "Stopped at Session.cpp:41". Click to expand (arguments and result); click a file row to open it at the
  line.
- **Approval cards** inline in the conversation (§5): what Claude wants to do, Allow once / Allow for this session /
  Deny, and for edits a diff preview.
- **Input box** with: Enter to send, Shift+Enter for a newline, Esc or a Stop button to interrupt the turn,
  `@` to mention a file or a symbol (completion from `projectindex`), and attachment chips (§6).
- **Header:** model picker, a new-conversation button, the conversation list for this workspace, and a usage line
  (tokens and, with an API key, cost for this conversation; see `agent-sdk-optimization.md` §6).
- **Status bar:** "Claude: working…" with the current tool, visible even when the panel is hidden.

Entry points elsewhere in the IDE, each starting or continuing a conversation with the context attached:
- Editor context menu on a selection: **Ask Claude**, **Explain**, **Fix**.
- Problems list: **Fix with Claude** on a problem (attaches the problem and the lines around it).
- Debugger, when stopped on an exception or breakpoint: **Ask Claude why** (attaches the stop reason, the stack and
  the locals of the selected frame).
- Build failure: **Fix build errors** (attaches the first N problems).
- Designer: **Ask Claude** on the selected controls (attaches the `.newui` subtree as JSON5). Designer tools for
  Claude come later (§8, C-6).

## 4. IDE ↔ sidecar messages

One JSON object per line. The IDE sends:

| Message | Fields |
|---|---|
| `start` | `conversationId` (new or existing), `resumeSessionId?`, `model`, `cwd` (open folder), `policy` (§5) |
| `prompt` | `conversationId`, `text`, `attachments[]` (§6) |
| `interrupt` | `conversationId` |
| `approval` | `requestId`, `decision` (`allow` / `allowSession` / `deny`), `message?` (why, for a deny) |
| `shutdown` | — |

The sidecar sends:

| Message | Fields |
|---|---|
| `ready` | `sdkVersion` |
| `delta` | `conversationId`, `text` (streamed assistant text) |
| `message` | `conversationId`, the completed assistant message (text blocks and tool-use blocks) |
| `tool` | `conversationId`, `toolUseId`, `name`, `input`, then a second `tool` with `result` (summarized, §7) |
| `approve` | `requestId`, `tool`, `input`, `summary` (one line for the card) |
| `turnEnd` | `conversationId`, `sessionId`, `usage` (input, output, cache read/write tokens, cost if known), `stopReason` |
| `error` | `conversationId?`, `text` |

`SidecarHost` (in the IDE) reads lines on its own thread and posts each event to the UI run loop, as `DebugController`
does with snapshots. The UI never blocks on the sidecar.

## 5. Permissions

The sidecar's `can_use_tool` callback sends `approve` and waits for the IDE's `approval`. Rules, checked in the IDE (so
they're one place, shared with the MCP policy levels in `ide-mcp-security.md` §3):

| Kind | Default |
|---|---|
| Reading: `read_document`, `list_*`, `ide_status`, `read_output`, `build_status`/`build_output`, `list_problems`, debugger inspection, `Read`/`Grep`/`Glob` | allowed, no card |
| Editing an open or openable document (`edit_document`) | **allowed, applied live**, one undo step per edit, listed in the turn summary (below). Setting: *ask before each edit* |
| `save_document` | allowed (the user sees the edits already; saving is what a build needs) |
| Build, configure, run tests, debug launch, run-control | **ask once per conversation** ("Allow for this conversation") |
| `run_command` | ask, unless the command is marked safe for MCP |
| `open_folder`, `close_document` with unsaved changes, `debug_execute`, memory writes | ask every time |
| Web search / fetch | ask once per conversation |
| Anything outside the open folder | ask every time |

**Turn summary and undo.** At `turnEnd` the panel shows "Changed 4 files" with a list; each file opens a diff of
the turn (text before the turn's first edit vs now). **Undo this turn** reverts every edit of the turn in each
document. This needs a turn id passed with each `edit_document` call from the panel (a field the IDE adds, not the
model), and `DocumentEditService` recording the pre-turn text per document. Saved files are restored and saved again.

**Loop limit.** `max_turns` per prompt (default 40) and a soft limit on tool calls; when hit, the panel says so and
offers Continue.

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
| C-1 Sidecar and channel | Bundled CPython + SDK in the build output; `claude_panel.py`; `SidecarHost` (process under a job object, line protocol, restart on crash). | Unit tests on the protocol with a fake sidecar; a live round trip prints streamed text in Output. |
| C-2 Panel | Right-dock panel: streaming conversation, markdown and code blocks, tool rows, Stop, new conversation. | GUI test: send a prompt, see streamed text, stop a turn. |
| C-3 Permissions and turn undo | `can_use_tool` → approval cards; the rules in §5; turn ids on edits; turn summary with diffs; Undo this turn. | GUI test: a build asks once; Undo this turn restores two edited files. |
| C-4 Context | Automatic chips, `@file`/`@symbol`, and the entry points in §3 (selection, problem, debugger stop, build failure). | "Fix with Claude" on a compile error produces an edit at that line. |
| C-5 Sessions and usage | Conversations listed per workspace, resumed by SDK session id; usage line; model picker. | Close and reopen the IDE; the conversation resumes. |
| C-6 Designer | MCP tools for the Designer's model (selection, add controls, set properties, wire delegates through the existing codegen planners), following `integrate-claude-plan.md` §5's tool list. | "Add an OK and Cancel button bottom right" edits the open `.newui` as undoable steps. |

## 9. Open questions

1. Where conversations are stored: with the workspace state (`ide-plan.md` open question 2) or in one per-user folder.
2. Default for edits: apply live (proposed) or ask first. Live is faster and still undoable; asking is safer for
   large refactors. Possibly: live for edits under N lines, ask above that.
3. Whether a conversation can span folders (today the MCP tools follow the IDE's open folder).
4. Auth for distribution (API key vs the user's own login): `integrate-claude-plan.md` §7. Recheck Anthropic's terms
   before shipping to anyone else.
5. Whether outside Claude Code (through `.mcp.json`) and the panel may drive the same IDE at once. Proposed: yes, but
   the status bar shows which client did what, and edits carry the client's name in the undo history.
