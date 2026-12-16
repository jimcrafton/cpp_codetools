"""Claude panel C-0 spike (docs/ide-claude-panel-plan.md §8).

Runs the Agent SDK against a running codetools IDE through codetools_mcp.exe, from a console.
Usage: python spike.py --folder <open folder> --pipe <IDE mcp pipe> [--bridge <codetools_mcp.exe>] [--model m] [prompt]
"""

import argparse
import asyncio
import json
import sys
from pathlib import Path

from claude_agent_sdk import (
    AssistantMessage,
    ClaudeAgentOptions,
    ClaudeSDKClient,
    PermissionResultAllow,
    PermissionResultDeny,
    ResultMessage,
    StreamEvent,
    SystemMessage,
    ToolUseBlock,
    UserMessage,
)
from claude_agent_sdk.types import ToolResultBlock

SERVER = "codetools"
# Claude Code's own writers and shell: every change goes through edit_document (plan §2.5).
DISALLOWED = ["Edit", "Write", "MultiEdit", "NotebookEdit", "Bash"]
# No card for reading (plan §5); everything else reaches can_use_tool.
READ_ONLY = ["Read", "Grep", "Glob"] + [
    f"mcp__{SERVER}__{t}"
    for t in ("ide_status", "list_documents", "read_document", "open_document", "read_output",
              "build_presets", "build_status", "build_output", "list_problems", "cmake_target")
]

DEFAULT_PROMPT = (
    "In main.cpp, rename the function add to sum (its definition and its call). "
    "Then save the file, build it, and tell me whether the build succeeded."
)


def log(kind, text):
    print(f"\n[{kind}] {text}", flush=True)


async def can_use_tool(name, tool_input, context):
    # The spike allows codetools tools and logs them; the panel will ask the IDE instead.
    log("approve?", f"{name} {json.dumps(tool_input)[:300]}")
    if name.startswith(f"mcp__{SERVER}__"):
        return PermissionResultAllow()
    return PermissionResultDeny(message="Not allowed in the spike.")


def text_delta(event):
    if event.get("type") == "content_block_delta":
        delta = event.get("delta", {})
        if delta.get("type") == "text_delta":
            return delta.get("text", "")
    return None


async def run(args):
    server = {"command": args.bridge, "args": ["--no-launch", "--pipe", args.pipe]}
    if args.tee:
        # Diagnostics: log every MCP line through a proxy (tee script, log path).
        tee_script, tee_log = args.tee
        server = {"command": sys.executable, "args": [tee_script, tee_log, server["command"], *server["args"]]}
    options = ClaudeAgentOptions(
        cwd=args.folder,
        model=args.model,
        mcp_servers={SERVER: server},
        allowed_tools=READ_ONLY,
        disallowed_tools=DISALLOWED,
        can_use_tool=can_use_tool,
        include_partial_messages=True,
        setting_sources=[],   # none of the user's settings, hooks or CLAUDE.md files
        extra_args={"strict-mcp-config": None},   # no claude.ai connectors either: only mcp_servers
        max_turns=20,
        system_prompt={
            "type": "preset",
            "preset": "claude_code",
            "append": "You are running inside the codetools IDE. Change files only with the codetools "
                      "edit_document tool, so edits appear in the open editor and can be undone.",
        },
    )
    async with ClaudeSDKClient(options=options) as client:
        await client.query(args.prompt)
        async for msg in client.receive_response():
            if isinstance(msg, StreamEvent):
                text = text_delta(msg.event)
                if text:
                    print(text, end="", flush=True)
            elif isinstance(msg, SystemMessage) and msg.subtype == "init":
                servers = msg.data.get("mcp_servers")
                tools = [t for t in msg.data.get("tools", []) if t.startswith("mcp__")]
                log("init", f"mcp_servers={servers} mcp tools={len(tools)}")
            elif isinstance(msg, AssistantMessage):
                for block in msg.content:
                    if isinstance(block, ToolUseBlock):
                        log("tool", f"{block.name} {json.dumps(block.input)[:300]}")
            elif isinstance(msg, UserMessage) and isinstance(msg.content, list):
                for block in msg.content:
                    if isinstance(block, ToolResultBlock):
                        content = block.content if isinstance(block.content, str) else json.dumps(block.content)
                        log("result", f"{'ERROR ' if block.is_error else ''}{content[:300]}")
            elif isinstance(msg, ResultMessage):
                log("turnEnd", f"subtype={msg.subtype} session={msg.session_id} turns={msg.num_turns} "
                               f"cost={msg.total_cost_usd} usage={json.dumps(msg.usage)}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--folder", required=True)
    parser.add_argument("--pipe", required=True, help=r"full pipe path, e.g. \\.\pipe\codetools-spike")
    parser.add_argument("--bridge", default=str(Path(__file__).resolve().parents[2] / "out/ninja/ninja-debug/codetools_mcp.exe"))
    parser.add_argument("--model", default=None)
    parser.add_argument("--tee", nargs=2, metavar=("SCRIPT", "LOG"), default=None)
    parser.add_argument("prompt", nargs="?", default=DEFAULT_PROMPT)
    args = parser.parse_args()
    asyncio.run(run(args))
    return 0


if __name__ == "__main__":
    sys.exit(main())
