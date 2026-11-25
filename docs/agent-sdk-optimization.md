# Agent SDK Usage Optimization

Design notes for keeping agentic traffic low and cost-efficient in the Claude-powered
visual designer integration (VSIX + Python sidecar + Agent SDK).

## Goals

- Minimize tokens spent per user request without sacrificing accuracy.
- Prevent runaway tool-call loops.
- Keep the experience responsive for interactive canvas editing.
- Make cost/usage visible before it becomes a problem.

---

## 1. Tool Surface Design

The custom tools exposed to Claude are the single biggest lever, since their
schemas are resent every turn and their results become permanent context.

- **Scope tools per task, not globally.** Only register the tool set a given
  session actually needs (e.g. don't expose layout/styling tools during a
  pure wiring task). Use `ClaudeAgentOptions.allowedTools` per session type.
- **Return minimal tool results.** After a mutation (`add_node`,
  `connect_nodes`, `set_property`), return `{id, status}`, not a full
  serialized canvas. Provide a separate `get_canvas_state` tool Claude can
  call explicitly when it actually needs current state.
- **Support batch operations.** Prefer `add_nodes(list)` /
  `connect_many(pairs)` over one-item-at-a-time tools — each round trip
  re-sends the full accumulated context.
- **Keep schemas narrow and typed.** Tight enums/constraints reduce both
  token overhead and the chance of an invalid call that triggers a
  correction round trip.

## 2. Session Hygiene

- **Scope sessions to a task, not a document's lifetime.** Start a fresh
  session (or fork) when the user moves to an unrelated part of the design.
  Stale context is resent on every turn whether relevant or not.
- **Close sessions when a task is done.** Don't let unrelated follow-up
  requests pile into one ever-growing thread.
- **Configure context compaction.** Use the SDK's compaction thresholds
  (`ClaudeAgentOptions` compaction settings) so long sessions summarize
  automatically instead of growing unbounded.
  - Tune the **retention window** (recent turns kept verbatim, typically
    6–10 messages) vs. the **eviction window** (how much older content is
    eligible for summarization).
  - Consider a cheaper/faster model for the summarization step itself,
    distinct from the main reasoning model.

## 3. Prompt Caching

Caching is mostly automatic but easy to break by accident:

- Keep the **system prompt and tool schema stable** turn to turn — this is
  what gets cached.
- Avoid injecting dynamic, per-turn content (e.g. a full canvas dump) into
  the system prompt. Route that through a scoped tool call instead, so the
  cached prefix stays intact and only the tool result varies.

## 4. Model Selection

- Reserve the top-tier reasoning model for actual design decisions.
- Route simple/routine sub-tasks (schema/property lookups, validation
  checks, classification-style questions) to a cheaper/faster model.
- Consider subagents with different models for isolated subtasks so the
  main session doesn't pay top-tier rates for routine work.

## 5. Bounding the Loop

- Set an explicit **max tool calls per task** and/or **max turns**; stop and
  surface to the user rather than letting an ambiguous request spiral.
- Pair this with the `PreToolUse` confirmation gate (accept/reject UI on
  mutations) — this doubles as a natural loop breaker since the agent can't
  chain unreviewed mutations indefinitely.

## 6. Monitoring

- Track token usage per session (SDK usage reporting) — don't guess.
- Distinguish **cache misses** (bloated/unstable system prompt) from
  **genuine context growth** (long conversation) — the fix differs for each.
- Instrument early: usage patterns should inform which of the above
  techniques matter most for your actual workload, rather than applying all
  of them uniformly.

---

## Implementation Checklist

- [ ] Tool schemas scoped per session type, batch variants added
- [ ] Tool results trimmed to minimal payloads
- [ ] Session-per-task lifecycle implemented (not session-per-document)
- [ ] Context compaction thresholds configured and tuned
- [ ] System prompt stability audited for cache-breaking dynamic content
- [ ] Model routing in place for routine vs. reasoning-heavy calls
- [ ] Max turns / max tool calls enforced per task
- [ ] Per-session token usage logging wired up
