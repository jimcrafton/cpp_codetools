// The Usage panel's Context tab (docs/ide-claude-panel-plan.md §3): the engine's get_context_usage() breakdown, as
// Claude Code's /context shows it, plus what the IDE added to the system prompt. Fed the sidecar's events; no I/O.
#pragma once

#include <claudepanel/sidecar_host.h>

#include <ctime>
#include <memory>
#include <string>

namespace claudepanel {

class ContextTracker {
public:
    static constexpr std::size_t kMaxListed = 40;   // rows per list (MCP tools, memory files, ...) before "N more"

    // "context" keeps the reply; "started" marks the kept one as the last conversation's.
    void onEvent(const SidecarEvent& event, std::time_t now);
    // A request the IDE could not send (the sidecar is not running).
    void setError(const std::string& error, std::time_t now);

    bool hasBreakdown() const { return reply_ != nullptr; }
    // The Context tab's text.
    std::string report() const;

private:
    std::shared_ptr<const mcp::JsonReply> reply_;   // the last "context" with usage
    std::time_t replyAt_ = 0;
    bool fromEarlierConversation_ = false;
    std::string error_;                             // the last "context" with error, cleared by a good one
    std::time_t errorAt_ = 0;
    std::string systemAppend_;
};

} // namespace claudepanel
