// DebugService: named JSON commands over a DebugSession. The one place that defines argument names,
// validation, result shapes and output caps; the MCP server (and later the GUI test driver) sit on it.
// JSON is the json5 library newui uses (header-only, std-only).
#pragma once

#include "dbg/session.h"

#include <json5/json5.hpp>
#include <json5/json5_builder.hpp>
#include <json5/json5_input.hpp>
#include <json5/json5_output.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dbg {

// Cumulative: Standard includes ReadOnly, Full includes Standard.
enum class PolicyLevel { ReadOnly, Standard, Full };

struct ParamInfo {
    std::string name;
    std::string type; // string | integer | boolean
    std::string description;
};

struct CommandInfo {
    std::string name;
    std::string description;
    std::vector<ParamInfo> params;
    std::vector<std::string> required;
    PolicyLevel level = PolicyLevel::ReadOnly; // lowest policy that may call it
};

// A json5::document on the heap, so it can be returned and stored by value. json5::document's own
// move constructor relinks its internal pointers against the already-moved-from buffers and corrupts a
// non-empty document, so documents must never be moved: this box moves the pointer instead.
class JsonReply {
public:
    JsonReply() : doc_(std::make_unique<json5::document>()) {}
    json5::document& doc() { return *doc_; }
    const json5::document& doc() const { return *doc_; }
    json5::value operator[](std::string_view key) const { return (*doc_)[key]; }
    json5::value operator[](size_t index) const { return (*doc_)[index]; }

private:
    std::unique_ptr<json5::document> doc_;
};

class DebugService {
public:
    explicit DebugService(PolicyLevel policy = PolicyLevel::Standard);
    ~DebugService();

    void setPolicy(PolicyLevel policy) { policy_ = policy; }
    PolicyLevel policy() const { return policy_; }
    // debug_launch only starts executables under one of these folders; empty = no restriction.
    void setLaunchRoots(std::vector<std::filesystem::path> roots) { launchRoots_ = std::move(roots); }

    // Commands the current policy allows.
    std::vector<CommandInfo> commands() const;

    // Always returns an object: {"ok":true,...} or {"ok":false,"error":"..."} (plus "stale":true and the
    // current "snapshot" when ifVersion no longer matches). Run-control commands block until the next
    // stop or timeoutMs (default 30000); on timeout they return "state":"running","timedOut":true.
    JsonReply call(const std::string& name, const json5::value& args);
    // Same, with the arguments as JSON text (empty = none). A text that does not parse is an error result.
    // (Not an overload of call(): a string literal would silently bind to json5::value(bool).)
    JsonReply callText(const std::string& name, std::string_view argsJson);

    // The snapshot as compact JSON text (the debug://snapshot resource).
    std::string snapshotText();

    DebugSession& session() { return session_; }

private:
    DebugSession session_;
    PolicyLevel policy_;
    std::vector<std::filesystem::path> launchRoots_;
};

// obj[key], but null when `obj` is not an object or has no such key. json5's own operator[] returns a
// zero-initialised value for a missing key, which reads as the number 0 and fails is_null().
json5::value jget(const json5::value& obj, std::string_view key);

// Compact, quoted-key JSON (what goes on the wire).
std::string toJsonText(const json5::document& doc);
inline std::string toJsonText(const JsonReply& reply) {
    return toJsonText(reply.doc());
}

// The json5 writer neither escapes control characters nor checks UTF-8, and debuggee strings can hold
// anything: replaces invalid UTF-8, NULs and control characters (except \n \r \t) with U+FFFD.
std::string sanitizeUtf8(std::string_view s);

} // namespace dbg
