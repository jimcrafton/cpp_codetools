"""The codetools IDE's Claude sidecar (docs/ide-claude-panel-plan.md).

Runs the Agent SDK for the IDE's Claude panel. Talks to the IDE over stdin/stdout, one JSON object per line (plan §4).
Billing safety (plan §5a) is enforced here as well as in the IDE: credentials only from the IDE, a usage limit ends
the turn and refuses prompts, any sign of paid usage stops everything, nothing ever accepts paid usage.
"""

from __future__ import annotations

import asyncio
import dataclasses
import json
import os
import re
import subprocess
import sys
import threading
import time
import uuid
import warnings
from pathlib import Path
from typing import Any, Callable

# The IDE's read-only MCP tools are pre-approved on purpose (the IDE gates them itself), so they skip can_use_tool;
# every other tool, Read/Grep/Glob and the IDE tools that read a named file included, goes through it.
warnings.filterwarnings("ignore", message=r"can_use_tool will not be invoked")

PROTOCOL_VERSION = 1
MAX_LINE_BYTES = 16 * 1024 * 1024
APPROVAL_TIMEOUT_SECONDS = 600
PATH_CHECK_TIMEOUT_SECONDS = 10
PATH_HOOK_TIMEOUT_SECONDS = 30   # the engine's wait for path_hook; longer than the path check's own
TOOL_RESULT_CHARS = 2000
SERVER = "codetools"

# The engine is the user's own Claude Code: codetools doesn't ship one. Not older than the one this SDK version was made with:
# the billing checks (plan §5a) read what the engine reports.
MINIMUM_ENGINE = (2, 1, 348)
ENGINE_VERSION_TIMEOUT_SECONDS = 20
INSTALL_ENGINE = ("In PowerShell, run  irm https://claude.ai/install.ps1 | iex  and then  claude  once to sign in. After that, "
                  "send your prompt again.")

# Variables that choose credentials or a billed provider (plan §5a rule 1). The IDE leaves them all out; only its own
# API-key setting adds ANTHROPIC_API_KEY back, with API_KEY_MARKER.
CREDENTIAL_VARIABLES = (
    "ANTHROPIC_API_KEY",
    "ANTHROPIC_AUTH_TOKEN",
    "CLAUDE_CODE_OAUTH_TOKEN",
    "ANTHROPIC_BASE_URL",
    "GOOGLE_APPLICATION_CREDENTIALS",
)
CREDENTIAL_PREFIXES = ("CLAUDE_CODE_USE_", "AWS_", "ANTHROPIC_VERTEX_", "ANTHROPIC_AWS_", "ANTHROPIC_BEDROCK_",
                       "ANTHROPIC_FOUNDRY_")
API_KEY_MARKER = "CODETOOLS_PANEL_API_KEY_CHOSEN"

# Words that mean paid usage in an engine message (never in the model's own text).
PAID_WORDS = ("usage credit", "extra usage", "pay-as-you-go", "pay as you go", "overage", "api credit",
              "purchase credit", "buy credit", "spending cap", "auto-reload")
LIMIT_WORDS = ("rate limit", "rate_limit", "usage limit", "limit reached", "hit your limit", "limit will reset",
               "too many requests")
AUTH_WORDS = ("not logged in", "invalid api key", "authentication", "please run /login", "unauthorized", "oauth")

# The IDE's MCP tools that only read and name no file: pre-approved.
READ_ONLY_TOOLS = [
    f"mcp__{SERVER}__{t}"
    for t in ("ide_status", "list_documents", "read_output", "build_presets", "build_status", "build_output",
              "list_problems", "cmake_target", "list_commands", "designer_state", "designer_classes")
]
# The only built-in tools the engine gets (the SDK's `tools` option). Any other built-in is denied unasked.
BUILTIN_PATH_TOOLS = {"Read": ("file_path",), "Grep": ("path",), "Glob": ("path",)}
# The IDE's tools that read the file they name.
IDE_PATH_TOOLS = {f"mcp__{SERVER}__read_document": ("path",), f"mcp__{SERVER}__open_document": ("path",),
                  f"mcp__{SERVER}__debug_source": ("file",)}
# Gated by their paths in can_use_tool: every path is classified by the IDE (checkPath) before it is read. Under the
# open folder: allowed; elsewhere on this computer: asked; anything else: denied.
PATH_TOOLS = {**BUILTIN_PATH_TOOLS, **IDE_PATH_TOOLS}
BUILTIN_TOOLS = list(BUILTIN_PATH_TOOLS)
DISALLOWED_TOOLS = ["Edit", "Write", "MultiEdit", "NotebookEdit", "Bash", "BashOutput", "KillShell"]
MCP_PREFIX = f"mcp__{SERVER}__"
WILDCARDS = set("*?[{")
SYSTEM_APPEND = (
    "You are running inside the codetools IDE's Claude panel. Change files only with the codetools edit_document "
    "tool, so edits appear in the open editor and can be undone; save with save_document. Create files with new_file, "
    "targets with add_target and projects with new_project. A .newui file open in the "
    "Designer is changed only with the designer_* tools (designer_state, designer_classes, designer_edit, designer_wire). "
    "If the codetools tools are unavailable, say so and stop."
)


CONVENTIONS_MAX_BYTES = 16 * 1024   # the IDE cuts it to this already


def system_append(conventions: Any) -> str:
    """The fixed text after the engine's own prompt: ours, then the folder's CLAUDE.md (setting_sources stays [])."""
    if not isinstance(conventions, str) or not conventions.strip():
        return SYSTEM_APPEND
    data = conventions.encode("utf-8")[:CONVENTIONS_MAX_BYTES].decode("utf-8", errors="ignore")
    return (SYSTEM_APPEND + "\n\nThe project's conventions, from the CLAUDE.md at the root of the open folder:\n\n"
            + data)


def find_session_file(session_id: str, cwd: str | None) -> str | None:
    """Where the engine keeps a session's transcript, as the pinned SDK looks for it; None when it has none."""
    try:
        from claude_agent_sdk._internal.session_mutations import _find_session_file
    except ImportError:
        return None
    try:
        path = _find_session_file(session_id, cwd or None)
    except (ValueError, OSError):
        return None
    return str(path) if path is not None else None


# ---- guards (pure functions, tested on their own) ----

def engine_version(exe: str) -> tuple[int, ...] | None:
    """What `claude.exe --version` says; None when it can't be read. Sends nothing."""
    try:
        done = subprocess.run([exe, "--version"], stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=ENGINE_VERSION_TIMEOUT_SECONDS,
                              creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except (OSError, subprocess.SubprocessError):
        return None
    match = re.match(r"(\d+)\.(\d+)\.(\d+)", done.stdout.strip())
    return tuple(int(part) for part in match.groups()) if match else None


def find_engine(env: dict[str, str], version_of: Callable[[str], tuple[int, ...] | None] = engine_version) -> tuple[str | None, str]:
    """The user's claude.exe, or None and what to tell them. PATH's absolute folders (never the working directory), then the
    native installer's folder. Not npm's claude.cmd: the SDK refuses batch files."""
    folders = [folder.strip('"') for folder in env.get("PATH", "").split(os.pathsep)]
    folders.append(os.path.join(env.get("USERPROFILE", ""), ".local", "bin"))
    exe = next((str(Path(folder) / "claude.exe") for folder in folders
                if Path(folder).is_absolute() and os.path.isfile(Path(folder) / "claude.exe")), None)
    if exe is None:
        return None, "The Claude panel uses your own Claude Code, and it isn't installed (no claude.exe found). " + INSTALL_ENGINE
    version = version_of(exe)
    needed = ".".join(map(str, MINIMUM_ENGINE))
    if version is None:
        return None, f"{exe} didn't say its version, so the panel won't use it. It needs Claude Code {needed} or later."
    if version < MINIMUM_ENGINE:
        return None, (f"Your Claude Code is {'.'.join(map(str, version))} ({exe}), and the panel needs {needed} or later. "
                      "Run  claude update  in a terminal, then send your prompt again.")
    return exe, ""


def credential_variables(env: dict[str, str]) -> list[str]:
    """The credential-choosing variables set (non-empty) in env."""
    found = []
    for name, value in env.items():
        upper = name.upper()
        if not value:
            continue
        if upper in CREDENTIAL_VARIABLES or upper.startswith(CREDENTIAL_PREFIXES):
            found.append(name)
    return sorted(found)


def environment_problem(env: dict[str, str]) -> str | None:
    """Why this environment may not run the engine (plan §5a rule 2), or None."""
    found = credential_variables(env)
    chosen = env.get(API_KEY_MARKER) == "1"
    if chosen:
        others = [n for n in found if n.upper() != "ANTHROPIC_API_KEY"]
        if others:
            return "credential variables set besides the panel's API key: " + ", ".join(others)
        if "ANTHROPIC_API_KEY" not in [n.upper() for n in found]:
            return "the IDE chose an API key but none was given"
        return None
    if found:
        return ("credential variables in the environment that the IDE did not choose: " + ", ".join(found) +
                ". They could bill an API account instead of the subscription, so Claude will not start.")
    return None


def classify_rate_limit(info: dict[str, Any]) -> str:
    """What a rate-limit event means for the panel: 'paid', 'limit', 'overageAvailable', 'warn' or 'ok'."""
    status = info.get("status")
    window = info.get("rate_limit_type")
    overage = info.get("overage_status")
    if window == "overage":
        # An overage window in play: credits are being used, unless the engine says overage is off.
        if status == "rejected" and info.get("overage_disabled_reason"):
            return "limit"
        return "paid"
    if status == "rejected":
        if overage in ("allowed", "allowed_warning"):
            return "paid"   # the main window is spent and requests would go on to credits
        return "limit"
    if overage in ("allowed", "allowed_warning"):
        return "overageAvailable"
    if status == "allowed_warning":
        return "warn"
    return "ok"


def mentions(text: str, words: tuple[str, ...]) -> bool:
    lower = text.lower()
    return any(w in lower for w in words)


def classify_failure(api_status: int | None, texts: list[str]) -> str | None:
    """A failed result or error: 'paid', 'limit', 'billing', 'auth', 'server', 'error', or None for no failure."""
    joined = " ".join(t for t in texts if t)
    if mentions(joined, PAID_WORDS):
        return "paid"
    if api_status == 429 or mentions(joined, LIMIT_WORDS):
        return "limit"
    if api_status == 402 or mentions(joined, ("credit balance", "billing")):
        return "billing"
    if api_status in (401, 403) or mentions(joined, AUTH_WORDS):
        return "auth"
    if api_status is not None and api_status >= 500:
        return "server"
    if api_status is not None or joined:
        return "error"
    return None


def to_jsonable(obj: Any) -> Any:
    """SDK objects as plain JSON values, for the message log."""
    if dataclasses.is_dataclass(obj) and not isinstance(obj, type):
        out = {"_type": type(obj).__name__}
        for f in dataclasses.fields(obj):
            out[f.name] = to_jsonable(getattr(obj, f.name))
        return out
    if isinstance(obj, dict):
        return {str(k): to_jsonable(v) for k, v in obj.items()}
    if isinstance(obj, (list, tuple)):
        return [to_jsonable(v) for v in obj]
    if obj is None or isinstance(obj, (str, int, float, bool)):
        return obj
    return str(obj)


def text_delta(event: dict[str, Any]) -> str | None:
    if event.get("type") == "content_block_delta":
        delta = event.get("delta") or {}
        if delta.get("type") == "text_delta":
            return delta.get("text") or ""
    return None


def tool_paths(name: str, tool_input: dict, cwd: str | None) -> list[str]:
    """Every path a Read/Grep/Glob call would read, made absolute against the open folder (cwd). A missing path is
    the folder; a Glob pattern adds its fixed part before the first wildcard (an absolute or ../ pattern leaves it)."""
    base = cwd or ""

    def full(p: str) -> str:
        p = p.strip()   # " C:\\x" must not pass for a name in the folder if the engine trims it
        if p == "~" or p.startswith(("~/", "~\\")):
            p = os.path.expanduser(p)   # the engine reads ~ as the home folder
        return p if os.path.isabs(p) or p.startswith(("\\\\", "//")) else (os.path.join(base, p) if base else p)

    found = []
    for key in PATH_TOOLS.get(name, ()):
        value = tool_input.get(key)
        found.append(full(value) if isinstance(value, str) and value else base)
    if name == "Glob":
        pattern = tool_input.get("pattern")
        if isinstance(pattern, str) and pattern.strip():
            pattern = pattern.strip()
            if pattern.startswith(("~/", "~\\")):
                pattern = os.path.expanduser(pattern)
            parts = pattern.replace("\\", "/").split("/")
            fixed = []
            for part in parts:
                if any(c in WILDCARDS for c in part):
                    break
                fixed.append(part)
            prefix = "/".join(fixed)
            if pattern.startswith(("\\\\", "//")):
                prefix = "//" + prefix.lstrip("/")
            if prefix:
                root = tool_input.get("path")
                root = full(root) if isinstance(root, str) and root else base
                found.append(prefix if os.path.isabs(prefix) or prefix.startswith("//")
                             else (os.path.join(root, prefix) if root else prefix))
    return found


def path_refusal(checked: list[dict]) -> str | None:
    """Why these checked paths may not be read at all (not on this computer, or not a full path), or None."""
    for entry in checked:
        if entry.get("local"):
            continue
        kind = entry.get("kind") or "unknown"
        where = entry.get("path") or "(no path)"
        if kind in ("network share", "network drive"):
            return (f"{where} is on a {kind}. Claude may only read files on this computer: opening it would send "
                    "your Windows sign-in to that machine.")
        if kind in ("relative", "empty"):
            return f"{where} is not a full path (open a folder in the IDE first)."
        return f"{where} is a {kind}. Claude may only read files on this computer."
    return None


def short(value: Any, limit: int = TOOL_RESULT_CHARS) -> str:
    text = value if isinstance(value, str) else json.dumps(to_jsonable(value), ensure_ascii=False)
    return text if len(text) <= limit else text[:limit] + f"... ({len(text)} chars)"


# ---- the sidecar ----

class Sidecar:
    """One conversation's engine and the protocol around it. `send` writes one message to the IDE."""

    def __init__(self, sdk: Any, client_factory: Callable[[Any], Any], send: Callable[[dict], None],
                 approval_timeout: float = APPROVAL_TIMEOUT_SECONDS):
        self.sdk = sdk
        self.client_factory = client_factory
        self.send = send
        self.approval_timeout = approval_timeout
        self.client = None
        self.conversation_id = None
        self.turn: asyncio.Task | None = None
        self.limit: dict | None = None        # set: prompts refused until limitCleared
        self.paid: dict | None = None         # set: prompts refused for the rest of this process
        self.stop_turn: str | None = None     # why the running turn is being stopped
        self.approvals: dict[str, asyncio.Future] = {}
        self.path_checks: dict[str, asyncio.Future] = {}
        self.path_check_timeout = PATH_CHECK_TIMEOUT_SECONDS
        self.cwd: str | None = None
        self.allowed_this_conversation: set[str] = set()
        self.system_append = SYSTEM_APPEND
        self.find_session = find_session_file
        self.find_engine = lambda: find_engine(dict(os.environ))
        self.engine: str | None = None
        self.delete_session = lambda session_id, cwd: sdk.delete_session(session_id, directory=cwd or None)
        self.pending_model: str | None = None   # a model change asked for during a turn
        self.protocol_errors = 0
        self.closing = False

    # -- IDE messages --

    async def handle_line(self, line: bytes) -> None:
        try:
            msg = json.loads(line.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as e:
            self.protocol_error(f"unreadable line: {e}")
            return
        if not isinstance(msg, dict) or not isinstance(msg.get("type"), str):
            self.protocol_error("a message must be an object with a type")
            return
        self.log("in", msg["type"], msg)
        handler = getattr(self, "on_" + msg["type"], None)
        if handler is None:
            self.protocol_error(f"unknown message type {msg['type']}")
            return
        try:
            await handler(msg)
        except KeyError as e:
            self.protocol_error(f"{msg['type']}: missing field {e}")

    def protocol_error(self, text: str) -> None:
        self.protocol_errors += 1
        self.log("in", "protocolError", {"text": text, "count": self.protocol_errors})

    async def on_start(self, msg: dict) -> None:
        if self.turn is not None and not self.turn.done():
            self.send({"type": "refused", "reason": "turnRunning", "text": "A turn is running."})
            return
        await self.close_client()
        self.conversation_id = msg["conversationId"]
        self.cwd = msg.get("cwd") or None
        self.allowed_this_conversation.clear()
        self.pending_model = None
        self.system_append = system_append(msg.get("conventions"))
        resume = msg.get("resumeSessionId") or None
        if resume and self.find_session(resume, self.cwd) is None:
            # The engine no longer has it: say so instead of starting a different conversation under its name.
            self.send({"type": "error", "conversationId": self.conversation_id, "kind": "sessionNotFound",
                       "sessionId": resume, "text": "The engine no longer has this conversation, so it cannot continue."})
            return
        self.engine, problem = await asyncio.to_thread(self.find_engine)
        if self.engine is None:
            self.send({"type": "error", "conversationId": self.conversation_id, "kind": "engineMissing", "text": problem})
            return
        options = self.options(msg)
        self.client = self.client_factory(options)
        try:
            await self.client.connect()
        except Exception as e:  # noqa: BLE001 - every SDK failure is reported
            self.client = None
            self.send({"type": "error", "conversationId": self.conversation_id, "kind": "start",
                       "text": f"Claude could not start: {type(e).__name__}: {e}"})
            return
        self.send({"type": "started", "conversationId": self.conversation_id})

    async def on_prompt(self, msg: dict) -> None:
        text = msg["text"]
        refusal = self.refusal()
        if refusal is None and self.client is None:
            refusal = ("notStarted", "No conversation is started.")
        if refusal is None and self.turn is not None and not self.turn.done():
            refusal = ("turnRunning", "A turn is already running.")
        if refusal is not None:
            self.send({"type": "refused", "conversationId": self.conversation_id, "reason": refusal[0],
                       "text": refusal[1]})
            return
        self.stop_turn = None
        self.turn = asyncio.create_task(self.run_turn(text))

    async def on_interrupt(self, msg: dict) -> None:
        if self.turn is not None and not self.turn.done():
            await self.stop("user", None)

    async def on_approval(self, msg: dict) -> None:
        future = self.approvals.pop(msg["requestId"], None)
        if future is None or future.done():
            self.protocol_error(f"approval for unknown request {msg['requestId']}")
            return
        future.set_result((msg["decision"], msg.get("message") or ""))

    async def on_pathCheck(self, msg: dict) -> None:
        future = self.path_checks.pop(msg["requestId"], None)
        if future is None or future.done():
            self.protocol_error(f"path check for unknown request {msg['requestId']}")
            return
        future.set_result(msg.get("paths") if isinstance(msg.get("paths"), list) else [])

    async def on_limitCleared(self, msg: dict) -> None:
        self.limit = None   # paid usage is never cleared here

    async def on_setModel(self, msg: dict) -> None:
        model = msg.get("model") or None
        if self.client is None:
            return   # the next start carries it
        if self.turn is not None and not self.turn.done():
            self.pending_model = model or ""
            return
        await self.apply_model(model)

    async def apply_model(self, model: str | None) -> None:
        try:
            await self.client.set_model(model)
        except Exception as e:  # noqa: BLE001 - reported, the conversation goes on
            self.send({"type": "error", "conversationId": self.conversation_id, "kind": "setModel",
                       "text": f"The model could not be changed: {type(e).__name__}: {e}"})
            return
        self.send({"type": "modelSet", "conversationId": self.conversation_id, "model": model or ""})

    async def on_findSession(self, msg: dict) -> None:
        path = self.find_session(msg["sessionId"], msg.get("cwd") or None)
        reply = {"type": "sessionFound", "requestId": msg.get("requestId", ""), "found": path is not None}
        if path is not None:
            reply["path"] = path
        self.send(reply)

    async def on_deleteSession(self, msg: dict) -> None:
        reply = {"type": "sessionDeleted", "requestId": msg.get("requestId", ""), "deleted": False}
        try:
            self.delete_session(msg["sessionId"], msg.get("cwd") or None)
            reply["deleted"] = True
        except (ValueError, OSError) as e:   # FileNotFoundError is an OSError
            reply["text"] = f"{type(e).__name__}: {e}"
        self.send(reply)

    async def on_contextRequest(self, msg: dict) -> None:
        await self.send_context(requested=True)

    async def on_shutdown(self, msg: dict) -> None:
        self.closing = True
        if self.turn is not None and not self.turn.done():
            await self.stop("shutdown", None)
        await self.close_client()

    # -- guards --

    def refusal(self) -> tuple[str, str] | None:
        if self.paid is not None:
            return ("paidUsageDetected", "Stopped: the engine reported pay-as-you-go usage. Restart the IDE after "
                                         "checking Settings > Usage on claude.ai.")
        if self.limit is not None:
            return ("limitReached", "The Claude usage limit is reached. Nothing more is sent until it resets.")
        return None

    async def stop(self, reason: str, raw: Any) -> None:
        """Ends the running turn (once)."""
        if self.stop_turn is None:
            self.stop_turn = reason
            for future in self.approvals.values():
                if not future.done():
                    future.set_result(("deny", "The turn was stopped."))
            for future in self.path_checks.values():
                if not future.done():
                    future.set_result([])
            if self.client is not None:
                try:
                    await self.client.interrupt()
                except Exception as e:  # noqa: BLE001
                    self.log("out", "interruptFailed", {"text": str(e)})

    async def limit_reached(self, window: str | None, resets_at: Any, raw: Any) -> None:
        self.limit = {"window": window, "resetsAt": resets_at}
        self.send({"type": "limitReached", "conversationId": self.conversation_id, "window": window,
                   "resetsAt": resets_at, "raw": to_jsonable(raw)})
        await self.stop("limit", raw)

    async def paid_usage(self, why: str, raw: Any) -> None:
        if self.paid is None:
            self.paid = {"why": why}
            self.send({"type": "paidUsageDetected", "conversationId": self.conversation_id, "why": why,
                       "raw": to_jsonable(raw)})
        await self.stop("paid", raw)

    async def paid_offer(self, raw: Any) -> None:
        # An offer to go on with paid usage comes at a limit: refuse it and treat it as that limit.
        self.limit = {"window": "paidOffer", "resetsAt": None}
        self.send({"type": "paidOfferRefused", "conversationId": self.conversation_id, "raw": to_jsonable(raw)})
        await self.stop("paidOffer", raw)

    # -- the engine --

    def options(self, start: dict) -> Any:
        sdk = self.sdk
        server = {"command": start["bridge"], "args": ["--no-launch", "--pipe", start["pipe"]]}
        return sdk.ClaudeAgentOptions(
            cli_path=self.engine,
            cwd=start.get("cwd") or None,
            model=start.get("model") or None,
            resume=start.get("resumeSessionId") or None,
            mcp_servers={SERVER: server},
            tools=list(BUILTIN_TOOLS),
            allowed_tools=list(READ_ONLY_TOOLS),
            disallowed_tools=list(DISALLOWED_TOOLS),
            can_use_tool=self.can_use_tool,
            # Before the engine's own decision: it allows what it finds inside the folder without can_use_tool. A hook
            # that fails refuses the call.
            hooks={"PreToolUse": [sdk.HookMatcher(matcher="|".join(BUILTIN_TOOLS), hooks=[self.path_hook],
                                                  timeout=PATH_HOOK_TIMEOUT_SECONDS, on_failure="block")]},
            include_partial_messages=True,
            setting_sources=[],
            extra_args={"strict-mcp-config": None},
            max_turns=int(start.get("maxTurns") or 40),
            system_prompt={"type": "preset", "preset": "claude_code", "append": self.system_append},
            stderr=lambda line: self.log("in", "engineStderr", {"text": line}),
        )

    async def can_use_tool(self, name: str, tool_input: dict, context: Any) -> Any:
        sdk = self.sdk
        refusal = self.refusal()
        if refusal is not None or self.stop_turn is not None:
            return sdk.PermissionResultDeny(message="The turn is stopped.", interrupt=True)
        if name in PATH_TOOLS:
            return await self.path_tool(name, tool_input)
        if not name.startswith(MCP_PREFIX):
            # Not a tool this panel knows (a new engine built-in, or another server's): never one click away.
            return sdk.PermissionResultDeny(message=f"This IDE does not let Claude use {name}.")
        return await self.ask_user(name, tool_input, name, f"{name} {short(tool_input, 200)}")

    async def path_tool(self, name: str, tool_input: dict) -> Any:
        """Read/Grep/Glob and read_document/open_document/debug_source: the IDE classifies every path. Under the open
        folder: allowed. Elsewhere on this computer: the user is asked. Anything else: denied without asking."""
        sdk = self.sdk
        refusal, outside = await self.classify_paths(name, tool_input)
        if self.stop_turn is not None or self.refusal() is not None:
            return sdk.PermissionResultDeny(message="The turn is stopped.", interrupt=True)
        if refusal is not None:
            return sdk.PermissionResultDeny(message=refusal)
        if not outside:
            return sdk.PermissionResultAllow()
        # "Allow for this conversation" covers these paths only, never the tool.
        key = name + "\n" + "\n".join(sorted(set(outside)))
        summary = f"{name} outside the open folder: {', '.join(outside)}"
        return await self.ask_user(name, tool_input, key, summary, outside_folder=True)

    async def path_hook(self, hook_input: dict, tool_use_id: str | None, context: Any) -> dict:
        """PreToolUse for Read/Grep/Glob: the same check, before the engine looks at the path itself. It only refuses
        or has the engine ask (can_use_tool, then the card); for a path under the folder it leaves the engine to it."""
        refusal, outside = await self.classify_paths(hook_input["tool_name"], hook_input.get("tool_input") or {})
        if self.stop_turn is not None or self.refusal() is not None:
            refusal = "The turn is stopped."
        if refusal is None and not outside:
            return {}
        return {"hookSpecificOutput": {
            "hookEventName": "PreToolUse",
            "permissionDecision": "ask" if refusal is None else "deny",
            "permissionDecisionReason": refusal or f"Outside the open folder: {', '.join(outside)}"}}

    async def classify_paths(self, name: str, tool_input: dict) -> tuple[str | None, list[str]]:
        """Why the call may not read its paths at all (or None), and those outside the open folder. A share, network
        drive, device, URL or relative path is refused, and so is a path the IDE did not check."""
        wanted = tool_paths(name, tool_input, self.cwd)
        checked = await self.check_paths(wanted)
        if checked is None:
            return "The IDE did not check the path in time, so it is not read.", []
        if len(checked) != len(wanted):
            return "The IDE's path check did not cover every path, so none is read.", []
        refusal = path_refusal(checked)
        if refusal is not None:
            self.send({"type": "pathDenied", "conversationId": self.conversation_id, "tool": name, "text": refusal})
            return refusal, []
        return None, [c.get("path") or "" for c in checked if not c.get("underFolder")]

    async def check_paths(self, wanted: list[str]) -> list[dict] | None:
        request_id = uuid.uuid4().hex
        future = asyncio.get_running_loop().create_future()
        self.path_checks[request_id] = future
        self.send({"type": "checkPath", "conversationId": self.conversation_id, "requestId": request_id,
                   "paths": wanted})
        try:
            return await asyncio.wait_for(future, self.path_check_timeout)
        except asyncio.TimeoutError:
            self.path_checks.pop(request_id, None)
            return None

    async def ask_user(self, name: str, tool_input: dict, key: str, summary: str, outside_folder: bool = False) -> Any:
        sdk = self.sdk
        if key in self.allowed_this_conversation:
            return sdk.PermissionResultAllow()
        request_id = uuid.uuid4().hex
        future = asyncio.get_running_loop().create_future()
        self.approvals[request_id] = future
        self.send({"type": "approve", "conversationId": self.conversation_id, "requestId": request_id,
                   "tool": name, "input": to_jsonable(tool_input), "summary": summary, "outsideFolder": outside_folder})
        try:
            decision, message = await asyncio.wait_for(future, self.approval_timeout)
        except asyncio.TimeoutError:
            self.approvals.pop(request_id, None)
            self.send({"type": "approvalTimedOut", "conversationId": self.conversation_id, "requestId": request_id})
            return sdk.PermissionResultDeny(message="No answer from the user in time.")
        if decision == "allowSession":
            self.allowed_this_conversation.add(key)
            return sdk.PermissionResultAllow()
        if decision == "allow":
            return sdk.PermissionResultAllow()
        return sdk.PermissionResultDeny(message=message or "The user denied this.")

    async def run_turn(self, text: str) -> None:
        stop_reason = None
        try:
            await self.client.query(text)
            async for message in self.client.receive_response():
                stop_reason = await self.on_engine_message(message) or stop_reason
        except asyncio.CancelledError:
            raise
        except Exception as e:  # noqa: BLE001 - every SDK failure ends the turn visibly
            kind = classify_failure(None, [str(e)]) or "error"
            await self.on_failure(kind, f"{type(e).__name__}: {e}", {"exception": str(e)})
            stop_reason = "error"
        finally:
            if self.stop_turn is not None and stop_reason is None:
                stop_reason = self.stop_turn
            if not self.closing:
                self.send({"type": "turnFinished", "conversationId": self.conversation_id,
                           "stopReason": self.stop_turn or stop_reason or "completed"})
                await self.send_context()
                if self.pending_model is not None and self.client is not None:
                    model, self.pending_model = self.pending_model, None
                    await self.apply_model(model or None)

    async def on_failure(self, kind: str, text: str, raw: Any) -> None:
        if kind == "paid":
            await self.paid_usage(text, raw)
        elif kind == "limit":
            await self.limit_reached(None, None, raw)
        elif kind == "billing":
            await self.limit_reached("billing", None, raw)
        else:
            self.send({"type": "error", "conversationId": self.conversation_id, "kind": kind, "text": text})
            await self.stop(kind, raw)

    async def on_engine_message(self, message: Any) -> str | None:
        sdk = self.sdk
        if not isinstance(message, sdk.StreamEvent):
            self.log("in", type(message).__name__, to_jsonable(message))
        if isinstance(message, sdk.StreamEvent):
            text = text_delta(message.event or {})
            if text:
                self.send({"type": "delta", "conversationId": self.conversation_id, "text": text})
            return None
        if isinstance(message, sdk.RateLimitEvent):
            info = message.rate_limit_info
            raw = dict(info.raw or {})
            for key in ("status", "rate_limit_type", "overage_status", "overage_disabled_reason", "resets_at",
                        "utilization", "overage_resets_at"):
                raw.setdefault(key, getattr(info, key, None))
            self.send({"type": "rateLimit", "conversationId": self.conversation_id, "status": info.status,
                       "window": info.rate_limit_type, "resetsAt": info.resets_at, "utilization": info.utilization,
                       "overageStatus": info.overage_status, "raw": to_jsonable(raw)})
            verdict = classify_rate_limit(raw)
            if verdict == "paid":
                await self.paid_usage("the engine reported pay-as-you-go usage", raw)
            elif verdict == "limit":
                await self.limit_reached(info.rate_limit_type, info.resets_at, raw)
            return None
        if isinstance(message, sdk.SystemMessage):
            data = message.data or {}
            if message.subtype == "init":
                await self.on_init(data)
            elif mentions(json.dumps(to_jsonable(data)), PAID_WORDS):
                await self.paid_offer({"subtype": message.subtype, "data": data})
            return None
        if isinstance(message, sdk.AssistantMessage):
            blocks = []
            for block in message.content:
                if isinstance(block, sdk.TextBlock):
                    blocks.append({"type": "text", "text": block.text})
                elif isinstance(block, sdk.ToolUseBlock):
                    blocks.append({"type": "toolUse", "id": block.id, "name": block.name})
                    self.send({"type": "tool", "conversationId": self.conversation_id, "toolUseId": block.id,
                               "name": block.name, "input": to_jsonable(block.input)})
            self.send({"type": "message", "conversationId": self.conversation_id, "content": blocks})
            error = getattr(message, "error", None)
            if error == "rate_limit":
                await self.limit_reached(None, None, {"assistantError": error})
            elif error == "billing_error":
                await self.limit_reached("billing", None, {"assistantError": error})
            elif error == "authentication_failed":
                await self.on_failure("auth", "Claude is not signed in (authentication failed).", {"error": error})
            elif error in ("server_error", "invalid_request", "unknown"):
                await self.on_failure("server" if error == "server_error" else "error", f"API error: {error}",
                                      {"error": error})
            return None
        if isinstance(message, sdk.UserMessage) and isinstance(message.content, list):
            for block in message.content:
                if isinstance(block, sdk.ToolResultBlock):
                    self.send({"type": "tool", "conversationId": self.conversation_id,
                               "toolUseId": block.tool_use_id, "result": short(block.content or ""),
                               "isError": bool(block.is_error)})
            return None
        if isinstance(message, sdk.ResultMessage):
            usage = message.usage or {}
            self.send({"type": "turnEnd", "conversationId": self.conversation_id, "sessionId": message.session_id,
                       "numTurns": message.num_turns, "subtype": message.subtype,
                       "terminalReason": getattr(message, "terminal_reason", None),
                       "costUsdEstimate": message.total_cost_usd, "usage": to_jsonable(usage)})
            if message.is_error:
                texts = list(getattr(message, "errors", None) or []) + [message.result or "", message.subtype]
                kind = classify_failure(getattr(message, "api_error_status", None), texts)
                if message.subtype == "error_max_turns":
                    return "maxTurns"
                if kind is not None:
                    await self.on_failure(kind, " ".join(t for t in texts if t), to_jsonable(message))
                    return kind
            return None
        return None

    async def on_init(self, data: dict) -> None:
        source = data.get("apiKeySource") or "none"
        self.send({"type": "account", "conversationId": self.conversation_id,
                   "auth": "login" if source in ("none", None) else "apiKey", "apiKeySource": source})
        servers = data.get("mcp_servers") or []
        ours = [s for s in servers if s.get("name") == SERVER]
        others = [s.get("name") for s in servers if s.get("name") != SERVER]
        if others:
            self.log("in", "unexpectedMcpServers", {"names": others})
        if not ours or ours[0].get("status") != "connected":
            await self.on_failure("toolsUnavailable", "The IDE's tools are not available to Claude (codetools MCP "
                                  f"server {ours[0].get('status') if ours else 'missing'}).", {"mcp_servers": servers})

    async def send_context(self, requested: bool = False) -> None:
        # Every reply carries systemAppend: the context view shows what the IDE added to the system prompt.
        reply = {"type": "context", "conversationId": self.conversation_id, "systemAppend": self.system_append}
        if self.client is None:
            if requested:
                self.send({**reply, "error": "No conversation is running yet."})
            return
        try:
            usage = await self.client.get_context_usage()
        except Exception as e:  # noqa: BLE001
            self.log("in", "contextFailed", {"text": str(e)})
            self.send({**reply, "error": f"The engine did not report its context: {e}"})
            return
        self.send({**reply, "usage": to_jsonable(usage)})

    async def close_client(self) -> None:
        client, self.client = self.client, None
        if client is not None:
            try:
                await client.disconnect()
            except Exception as e:  # noqa: BLE001
                self.log("out", "disconnectFailed", {"text": str(e)})

    def log(self, direction: str, kind: str, data: Any) -> None:
        self.send({"type": "log", "direction": direction, "kind": kind, "time": time.time(), "data": data})


# ---- process plumbing ----

class LineWriter:
    """Writes protocol messages to stdout, one per line, UTF-8, from any thread."""

    def __init__(self, stream):
        self.stream = stream
        self.lock = threading.Lock()

    def __call__(self, msg: dict) -> None:
        data = (json.dumps(msg, ensure_ascii=False, default=str) + "\n").encode("utf-8")
        with self.lock:
            self.stream.write(data)
            self.stream.flush()


def read_lines(stream, loop: asyncio.AbstractEventLoop, queue: asyncio.Queue, on_oversize: Callable[[int], None]):
    """Reader thread: complete lines to the queue, None at EOF; an over-long line is dropped."""
    while True:
        line = stream.readline(MAX_LINE_BYTES + 1)
        if not line:
            break
        if len(line) > MAX_LINE_BYTES and not line.endswith(b"\n"):
            dropped = len(line)
            while True:   # skip the rest of it
                rest = stream.readline(MAX_LINE_BYTES)
                dropped += len(rest)
                if not rest or rest.endswith(b"\n"):
                    break
            loop.call_soon_threadsafe(on_oversize, dropped)
            continue
        loop.call_soon_threadsafe(queue.put_nowait, line)
    loop.call_soon_threadsafe(queue.put_nowait, None)


async def serve(sdk, client_factory, stdin, send) -> int:
    sidecar = Sidecar(sdk, client_factory, send)
    loop = asyncio.get_running_loop()
    queue: asyncio.Queue = asyncio.Queue()
    threading.Thread(target=read_lines, daemon=True,
                     args=(stdin, loop, queue, lambda n: sidecar.protocol_error(f"line of {n} bytes dropped"))).start()
    send({"type": "ready", "protocol": PROTOCOL_VERSION, "sdkVersion": getattr(sdk, "__version__", "?"),
          "pid": os.getpid()})
    while True:
        line = await queue.get()
        if line is None:
            break
        if not line.strip():
            continue
        await sidecar.handle_line(line)
        if sidecar.closing:
            break
    if sidecar.turn is not None and not sidecar.turn.done():
        await sidecar.stop("shutdown", None)
        try:
            await asyncio.wait_for(sidecar.turn, 3)
        except (asyncio.TimeoutError, Exception):  # noqa: BLE001
            sidecar.turn.cancel()
    await sidecar.close_client()
    return 0


def main() -> int:
    send = LineWriter(sys.stdout.buffer)
    problem = environment_problem(dict(os.environ))
    if problem is not None:
        send({"type": "error", "kind": "environment", "fatal": True, "text": problem})
        return 3
    try:
        import claude_agent_sdk as sdk
    except Exception as e:  # noqa: BLE001
        send({"type": "error", "kind": "sdkMissing", "fatal": True, "text": f"the Agent SDK cannot load: {e}"})
        return 4
    return asyncio.run(serve(sdk, lambda options: sdk.ClaudeSDKClient(options=options), sys.stdin.buffer, send))


if __name__ == "__main__":
    code = main()
    # The stdin reader thread can still be blocked in readline, and interpreter shutdown then dies on the stdin lock
    # (0xC0000005). Every message is flushed when written, so skip the shutdown.
    sys.stdout.flush()
    os._exit(code)
