// Reading the JSON bobc writes: a build's problem lines and `bobc --serve`'s answers.
#pragma once

#include "build/bobanalysis.h"

#include <mcp/json.h>

namespace build::bobjson {

inline std::size_t number(const json5::value& obj, std::string_view key) {
    const json5::value v = mcp::jget(obj, key);
    return v.is_number() && v.get<double>() > 0 ? static_cast<std::size_t>(v.get<double>()) : 0;
}

inline std::string text(const json5::value& obj, std::string_view key) {
    const json5::value v = mcp::jget(obj, key);
    return v.is_string() ? std::string(v.get_c_str()) : std::string();
}

inline BobRange rangeOf(const json5::value& v) {
    return BobRange{number(v, "line"), number(v, "column"), number(v, "endLine"), number(v, "endColumn"),
                    number(v, "offset"), number(v, "endOffset")};
}

inline BobProblem problemOf(const json5::value& item) {
    BobProblem problem;
    problem.range = rangeOf(mcp::jget(item, "range"));
    problem.severity = text(item, "severity");
    problem.code = text(item, "code");
    problem.message = text(item, "message");
    const json5::value fixes = mcp::jget(item, "fixes");
    if (fixes.is_array()) {
        for (const json5::value& fix : json5::array_view(fixes)) {
            problem.fixes.push_back(BobFix{rangeOf(mcp::jget(fix, "range")), text(fix, "text")});
        }
    }
    return problem;
}

inline std::optional<BobRefusal> refusalOf(const json5::value& result) {
    const json5::value refusal = mcp::jget(result, "refusal");
    if (!refusal.is_object()) {
        return std::nullopt;
    }
    BobRefusal out{text(refusal, "code"), text(refusal, "message"), std::nullopt};
    const json5::value location = mcp::jget(refusal, "location");
    if (location.is_object()) {
        out.location = BobLocation{text(location, "path"), rangeOf(mcp::jget(location, "range"))};
    }
    return out;
}

inline std::vector<std::string> textsOf(const json5::value& list) {
    std::vector<std::string> out;
    if (list.is_array()) {
        for (const json5::value& item : json5::array_view(list)) {
            out.push_back(item.is_string() ? std::string(item.get_c_str()) : std::string());
        }
    }
    return out;
}

} // namespace build::bobjson
