#pragma once

#include <mcp/server.h>

#include <vector>

namespace codetools
{
    // The IDE's own MCP tools (not the debug_* ones), before the policy filters them. Std-only, so tests can check them
    // (every path argument is in mcp::pathArguments()).
    std::vector<mcp::ToolInfo> ideTools();
}
