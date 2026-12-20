// The tool arguments that hold a filesystem path, and the gate every MCP server runs on them before anything else
// touches the arguments (docs/ide-mcp-security.md §2). Opening a \\server path, or one on a mapped drive, sends the
// user's Windows (NTLM) sign-in to that host, so such a path is classified here, without touching it, and refused.
#pragma once

#include "mcp/json.h"
#include "mcp/policy.h"

#include <paths/paths.h>

#include <string>
#include <vector>

namespace mcp {

struct PathArgument {
    const char* tool;
    const char* argument;
};

// Every path-valued argument of the IDE's and cppdebug's tools. A new tool with a path argument goes here (a test checks
// that every ToolInfo parameter namesAPath is listed).
const std::vector<PathArgument>& pathArguments();
// path, exe, cwd, file, folder, header.
bool namesAPath(const std::string& argument);
// Why a path of `kind` is refused ("is on a network share: ..."); empty for a local drive, a relative path or none.
std::string pathRefusal(paths::PathKind kind);
bool isPathArgument(const std::string& tool, const std::string& argument);

// Checks each path argument of `tool` in `args` with paths::CheckedPath (links read, never followed; nothing on a network
// touched). Below the full policy a network share, network drive, device or URL is refused: the reason, naming the kind,
// is returned; empty = go on. debug_open_dump's path is let through when `dumpsAsk` (the host asks the user about it).
std::string refusePathArguments(const std::string& tool, const json5::value& args, PolicyLevel level, bool dumpsAsk);

} // namespace mcp
