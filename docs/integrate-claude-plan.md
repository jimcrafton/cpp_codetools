> **Superseded.** By [ide-claude-panel-plan.md](ide-claude-panel-plan.md): Claude runs in the codetools IDE, not in Visual Studio. Kept for history.

# Plan: Integrating Claude into the C++ Visual Designer (VS 2026 VSIX)

## 1. Context

- The visual designer's core is native C++.
- It ships as a VSIX extension for Visual Studio 2026, which means it already
  runs inside `devenv.exe` with a managed (.NET) extensibility layer
  (VSPackage/MEF), interoperating with the native core via P/Invoke or C++/CLI.
- Goal: let users describe changes in natural language and have them executed
  accurately against the actual design (not generated source text).

## 2. Architectural Decision

Two integration models were considered:

| Option | Description | Verdict |
|---|---|---|
| **IDE-bridge / terminal pattern** | User runs `claude` themselves in a terminal; extension implements the "IDE half" of Claude Code's integration protocol (selection context, diagnostics, native diff) — the pattern used by community VS extensions (e.g. `firish/claude_code_vs`). | Rejected: works by generating/diffing source text, an extra lossy translation step for a structured visual model. |
| **Agent-driven, tool-based** | Claude acts as an agent via the **Claude Agent SDK**, calling custom tools that operate directly on the designer's in-memory model (nodes, connections, properties) instead of generated code. | **Chosen** — most accurate mapping from user intent to executed change; no diff/regeneration step to drift. |

Anthropic has no official Visual Studio (full IDE) extension — only an
official VS Code extension and unofficial community VSIX projects for full
Visual Studio. This doesn't block the agent-driven approach, which doesn't
depend on either.

## 3. High-Level Architecture

```
VS 2026 (devenv.exe)
 └─ VSIX extension (managed .NET layer)
     ├─ Tool window: chat UI, canvas selection context
     ├─ Interop bridge → native C++ designer core (existing P/Invoke/C++/CLI)
     └─ Process-owns → Python sidecar (bundled interpreter)
                          ├─ Claude Agent SDK (ClaudeSDKClient)
                          ├─ Custom in-process MCP tools (canvas ops)
                          ├─ Hooks (PreToolUse confirmation gate)
                          └─ IPC server (stdio / named pipe / socket / gRPC)
```

The Agent SDK is Python/TypeScript only, so it runs in a **sidecar process**
rather than being linked into the native C++ core directly. The managed .NET
layer you already have (required by the VSIX extensibility model) owns and
talks to that sidecar, then relays tool calls into the native designer core
through your existing interop path.

## 4. Components and Libraries

**Python sidecar**
- `claude-agent-sdk` (Python package)
- Claude Code CLI resolvable on PATH, or bundled with `cli_path` set explicitly
- `anyio` for the asyncio event loop the SDK's async interface runs on
- Bundled Python runtime (e.g. `python-build-standalone`) — do not depend on
  a system Python install
- IPC library matching the chosen transport (see below)

**IPC transport (pick one)**
- JSON-over-stdio (simplest, good starting point)
- Named pipes / local TCP socket (better for bidirectional streaming)
- gRPC (typed contracts, more setup)

**.NET managed layer**
- `System.Diagnostics.Process` to spawn/own the sidecar's lifecycle
- Matching IPC client for the chosen transport
- Existing interop bridge into the native C++ core (no new library — reuse
  what already hosts the native control in a VS tool window)

## 5. Sidecar Responsibilities

1. Maintain an asyncio event loop.
2. Listen on the IPC channel for requests from the .NET layer (prompt +
   current canvas selection/context).
3. (Superseded: the Designer's tools are the IDE MCP server's `designer_*` tools, C-6 of
   `ide-claude-panel-plan.md`.) Define custom tools via `@tool` / `create_sdk_mcp_server`, e.g.:
   - `get_canvas_state`
   - `add_node(s)`
   - `connect_nodes` / `connect_many`
   - `set_property`
   Each tool forwards the call over IPC to the .NET layer, which relays it
   into the native designer core and returns the result.
4. Run a persistent `ClaudeSDKClient` session (not one-shot `query()`) per
   open canvas/document, so multi-turn refinement works.
5. Register a `PreToolUse` hook that sends a proposed-change message back to
   the UI before a mutating tool executes, gating on user accept/reject —
   the visual-model equivalent of the native diff pattern, and a natural
   loop breaker against runaway tool chains.

## 6. .NET Layer Responsibilities

- Spawn the sidecar once per solution/session (or lazily on first chat
  message); manage its lifecycle and shut it down cleanly with VS.
- Route UI events (selection changed, chat message sent) into the sidecar
  over IPC.
- Present the chat UI in a dockable tool window, auto-injecting current
  canvas selection/state into prompts so the user doesn't have to describe
  context manually.
- Persist the SDK's `sessionId` per canvas/document so reopening a design
  resumes context.

## 7. Authentication & Billing

- **API key** (`ANTHROPIC_API_KEY`): standard pay-as-you-go token billing,
  no subscription required. Required path if this ships to other users —
  each user/org needs their own key (Anthropic doesn't allow third-party
  products to ride on claude.ai subscription login without prior approval).
- **OAuth login** (`claude login`) on your own Pro/Max/Team/Enterprise plan:
  usable for personal development/testing. As of now, Agent SDK usage under
  OAuth draws from the **same usage pool as normal subscription usage** —
  a proposed separate monthly "Agent SDK credit" was announced for June 15,
  2026 but was **paused by Anthropic on the day it was due to take effect**
  and was never activated. There is currently no extra bill stacked on top
  of the subscription price; the trade-off is that heavy agentic traffic
  can hit the plan's normal usage limits faster than interactive chat would.
  Anthropic has said a revised plan may come later with advance notice —
  worth rechecking before relying on this long-term.
- **Recommendation:** OAuth on Pro for local development now; move to
  API-key billing (yours or bring-your-own-key) before distributing to
  other users.

## 8. Reducing / Optimizing Agentic Traffic

See `agent-sdk-optimization.md` for full detail. Summary:

- Scope custom tools per task/session; keep tool results minimal; support
  batch operations.
- Session-per-task lifecycle (not session-per-document); configure context
  compaction thresholds.
- Keep system prompt/tool schema stable to preserve prompt caching; avoid
  dynamic per-turn content in the system prompt.
- Route routine sub-tasks to a cheaper/faster model; reserve the top-tier
  model for real design decisions.
- Bound the loop with max turns/tool calls per task, paired with the
  `PreToolUse` confirmation gate.
- Instrument per-session token usage before optimizing blindly.

## 9. Open Questions / Next Decisions

- [ ] Choose IPC transport (stdio vs. named pipe/socket vs. gRPC)
- [ ] Define the full custom-tool schema for the canvas model
- [ ] Decide session scoping granularity (per canvas, per feature, per task)
- [ ] Decide model-routing rules (which sub-tasks go to a cheaper model)
- [ ] Plan for shipping to other users: API key provisioning / billing model
- [ ] Revisit Agent SDK billing status periodically (paused credit plan may
      change with advance notice from Anthropic)

## 10. Reference Docs

- Agent SDK overview: https://code.claude.com/docs/en/agent-sdk/overview
- Agent SDK quickstart: https://code.claude.com/docs/en/agent-sdk/quickstart
- Managing costs: https://code.claude.com/docs/en/costs
- Agent SDK + Claude plan billing: https://support.claude.com/en/articles/15036540-use-the-claude-agent-sdk-with-your-claude-plan
