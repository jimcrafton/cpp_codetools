// The Claude panel's approval rules and its queue of questions (docs/ide-claude-panel-plan.md §5). The sidecar sends
// `approve` for each tool call that is not pre-approved; this decides whether the IDE answers at once or shows a card.
// No views and no I/O.
#pragma once

#include <cstddef>
#include <deque>
#include <set>
#include <string>

namespace claudepanel {

class Approvals {
public:
    static constexpr const char* kIdePrefix = "mcp__codetools__";
    static constexpr const char* kBuildGroup = "build";
    static constexpr const char* kDebugGroup = "debug";

    enum class Rule {
        Allow,        // no card: reads, live edits, and the tools the IDE's own bar asks about (ask once, not twice)
        AskOnce,      // a card; "for this conversation" covers the rule's group
        AskEachTime,  // a card, every call
        Deny,         // refused unasked
    };

    struct Request {
        std::string id;
        std::string tool;         // as the engine names it: "mcp__codetools__build_run", "Read"
        std::string summary;      // the sidecar's one line
        std::string inputJson;
        bool outsideFolder = false;   // Read/Grep/Glob outside the open folder (§5b)
        bool commandSafe = false;     // run_command: the command is marked safe for MCP
        // Filled by onApprove
        Rule rule = Rule::Deny;
        std::string group;
    };

    struct Decision {
        Rule rule = Rule::Deny;
        std::string group;    // AskOnce
        std::string reason;   // Deny
    };
    static Decision decide(const Request& request);

    // The IDE's tool name without its server prefix ("build_run"), or empty for any other tool.
    static std::string ideTool(const std::string& tool);

    enum class Action { Allow, Deny, Ask };
    // An `approve` arrived. Ask: it is queued, and current() shows the oldest. `reason` gets why, for Allow and Deny.
    Action onApprove(Request request, std::string& reason);

    enum class Answer { AllowOnce, AllowForConversation, AllowAlways, Deny };
    // The user answered the card for `id`. False when it is not waiting (answered, timed out, cleared).
    bool answer(const std::string& id, Answer answer);
    // Whether the card offers "Allow for this conversation", and "Always allow" (an AskOnce group only: never a path,
    // a command or a tool this list does not know).
    static bool offersConversation(const Request& request);
    static bool offersAlways(const Request& request) { return request.rule == Rule::AskOnce; }

    // The groups the user always allows ("build, debug"): their setting's and the open folder's. Unknown names are dropped.
    void setAlwaysAllowed(const std::string& groupsText);
    const std::set<std::string>& alwaysAllowed() const { return always_; }
    static std::string groupsText(const std::set<std::string>& groups);   // "build, debug"

    bool remove(const std::string& id);   // timed out
    // The turn ended or stopped: every waiting question goes (the caller denies them first if the sidecar still waits).
    void clearQueue() { queue_.clear(); }
    // A new conversation: what was allowed for the last one no longer is.
    void newConversation();

    const Request* current() const { return queue_.empty() ? nullptr : &queue_.front(); }
    const std::deque<Request>& waiting() const { return queue_; }
    bool allowedForConversation(const std::string& group) const { return groups_.count(group) != 0; }

    // What the call does, as "Claude wants to <action>": "build", "start debugging".
    static std::string action(const Request& request);
    // The card's words: "Claude wants to build", what exactly, and what an answer covers.
    static std::string title(const Request& request) { return "Claude wants to " + action(request); }
    static std::string detail(const Request& request);
    static std::string scope(const Request& request);
    static constexpr std::size_t kMaxDetailChars = 300;

private:
    std::deque<Request> queue_;
    std::set<std::string> groups_;   // AskOnce groups allowed for this conversation
    std::set<std::string> always_;   // and always (settings)
};

} // namespace claudepanel
