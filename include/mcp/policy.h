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

} // namespace mcp
