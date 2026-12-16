// How much an MCP client may do: the levels shared by cppdebug_mcp and the IDE (docs/ide-mcp-security.md §3).
#pragma once

#include <string>

namespace mcp {

// Cumulative: Standard includes ReadOnly, Full includes Standard.
enum class PolicyLevel { ReadOnly, Standard, Full };

// "read-only", "standard", "full".
const char* policyName(PolicyLevel level);
// Those names (case ignored, "readonly" too); false for anything else.
bool parsePolicy(const std::string& text, PolicyLevel& level);

// A dbgeng symbol path that reads only local folders and the Microsoft symbol server: ';'-separated elements, each a
// drive-letter folder (C:\syms), or srv*/cache* followed by drive-letter folders, empty parts (the default cache) and
// https://msdl.microsoft.com/download/symbols. Anything else (a \\server path, which sends the user's NTLM credentials,
// another server, symsrv*dll*...) is not: below the full policy it is refused, or in the IDE asked (ide-mcp-security.md §2).
bool localSymbolPath(const std::string& symbolPath);

} // namespace mcp
