#include "mcp/policy.h"

#include <algorithm>
#include <cctype>

namespace mcp {

const char* policyName(PolicyLevel level) {
    switch (level) {
    case PolicyLevel::ReadOnly:
        return "read-only";
    case PolicyLevel::Standard:
        return "standard";
    case PolicyLevel::Full:
        return "full";
    }
    return "?";
}

bool parsePolicy(const std::string& text, PolicyLevel& level) {
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "read-only" || lower == "readonly") {
        level = PolicyLevel::ReadOnly;
    } else if (lower == "standard") {
        level = PolicyLevel::Standard;
    } else if (lower == "full") {
        level = PolicyLevel::Full;
    } else {
        return false;
    }
    return true;
}

} // namespace mcp
