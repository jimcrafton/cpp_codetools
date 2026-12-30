// DebugService: named JSON commands over a debug session. The one place that defines argument names,
// validation, result shapes and output caps; the MCP server (and later the GUI test driver) sit on it.
// JSON is the json5 library newui uses (header-only, std-only).
#pragma once

#include "dbg/isession.h"

#include "mcp/json.h"
#include "mcp/policy.h"
#include "mcp/server.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace dbg {

using mcp::PolicyLevel;

using mcp::ParamInfo;

struct CommandInfo {
    std::string name;
    std::string description;
    std::vector<ParamInfo> params;
    std::vector<std::string> required;
    PolicyLevel level = PolicyLevel::ReadOnly; // lowest policy that may call it
};

using mcp::JsonReply;

class DebugService {
public:
    // With a DebugSession of its own.
    explicit DebugService(PolicyLevel policy = PolicyLevel::Standard);
    // Over a session someone else owns (the IDE's, so its panels follow what the tools do). It must outlive this.
    explicit DebugService(IDebugSession& session, PolicyLevel policy = PolicyLevel::Standard);
    ~DebugService();

    // Any thread.
    void setPolicy(PolicyLevel policy) { policy_ = policy; }
    PolicyLevel policy() const { return policy_.load(); }
    // debug_launch only starts executables under one of these folders (debug_source reads files outside them only from
    // the stack); empty = no restriction. Clears refuseAllLaunches. Any thread.
    void setLaunchRoots(std::vector<std::filesystem::path> roots);
    std::vector<std::filesystem::path> launchRoots() const;
    // No folder to launch from: debug_launch refuses everything (unlike an empty root list). Any thread.
    void refuseAllLaunches();
    bool launchesRefused() const;
    // Below the full policy, debug_launch/attach/open_dump refuse a symbolPath that is not local (paths::SymbolPath), and
    // debug_open_dump a dump that is not on a local drive: dbgeng would contact that host, and a \\server path or mapped
    // drive sends it the user's NTLM credentials. A host that asks the user about such paths itself (the IDE) turns this
    // off. Any thread.
    void setHostChecksSymbolPaths(bool checks) { hostChecksSymbolPaths_ = checks; }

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

    IDebugSession& session() { return session_; }

private:
    std::unique_ptr<IDebugSession> owned_;   // null over someone else's session
    IDebugSession& session_;
    std::atomic<PolicyLevel> policy_;
    mutable std::mutex rootsMutex_;
    std::vector<std::filesystem::path> launchRoots_;
    bool refuseAllLaunches_ = false;
    std::atomic<bool> hostChecksSymbolPaths_{false};
};

using mcp::jget;
using mcp::sanitizeUtf8;
using mcp::toJsonText;

} // namespace dbg
