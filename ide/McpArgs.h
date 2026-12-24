#pragma once

// Reading MCP tool arguments, with a fallback for a missing or mistyped one.

#include <mcp/json.h>

#include <optional>
#include <string>

namespace codetools
{
    inline std::string argString(const json5::value& args, const char* key)
    {
        const json5::value v = mcp::jget(args, key);
        return v.is_string() ? v.get_c_str() : "";
    }

    inline long long argInt(const json5::value& args, const char* key, long long fallback)
    {
        const json5::value v = mcp::jget(args, key);
        return v.is_number() ? static_cast<long long>(v.get<double>()) : fallback;
    }

    inline std::optional<long long> argOptionalInt(const json5::value& args, const char* key)
    {
        const json5::value v = mcp::jget(args, key);
        return v.is_number() ? std::optional<long long>(static_cast<long long>(v.get<double>())) : std::nullopt;
    }

    inline bool argBool(const json5::value& args, const char* key, bool fallback)
    {
        const json5::value v = mcp::jget(args, key);
        return v.is_boolean() ? v.get_bool() : fallback;
    }
}
