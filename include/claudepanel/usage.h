// What the Claude panel's Usage view shows (docs/ide-claude-panel-plan.md §3): the plan limits the engine reports, the
// pay-as-you-go state, and the tokens of this conversation and this IDE session. Fed the sidecar's events; no I/O.
#pragma once

#include <claudepanel/account_usage.h>
#include <claudepanel/sidecar_host.h>

#include <cstdint>
#include <ctime>
#include <map>
#include <string>

namespace claudepanel {

// 1234567 -> "1,234,567"
std::string groupDigits(std::int64_t n);

class UsageTracker {
public:
    // One plan-limit window as last reported ("five_hour", "seven_day", ...).
    struct Window {
        std::string status;            // allowed, allowed_warning, rejected
        double utilization = -1.0;     // 0..1; -1 when not reported
        std::int64_t resetsAt = 0;     // unix seconds; 0 when not reported
        std::time_t seen = 0;          // when the IDE received it
    };

    struct Tokens {
        std::int64_t input = 0;
        std::int64_t output = 0;
        std::int64_t cacheRead = 0;
        std::int64_t cacheWrite = 0;
        int turns = 0;
        double costUsd = 0.0;          // the engine's estimate at API prices
        bool hasCost = false;
    };

    // now: when the event arrived (the tests pass their own).
    void onEvent(const SidecarEvent& event, std::time_t now);

    const std::map<std::string, Window>& windows() const { return windows_; }
    const std::string& account() const { return account_; }        // "subscription", "API key", or empty
    const std::string& overageStatus() const { return overage_; }   // the last reported, or empty
    const Tokens& conversation() const { return conversation_; }
    // The panel switched conversations: `stored` is what the one shown now used before (zero for a new one). What this
    // IDE session used stays in session().
    void openConversation(const Tokens& stored);
    Tokens session() const;

    // The account's own report (fetchAccountUsage). A failure keeps the last good report, marked with its age.
    void setAccountUsage(const AccountUsage& usage, std::time_t now);
    void setAccountError(const std::string& error, std::time_t now);
    bool hasAccountUsage() const { return accountFetched_ != 0; }
    const AccountUsage& accountUsage() const { return accountUsage_; }
    // "5-hour 93%" from the account's report, or empty.
    std::string sessionUse() const;

    // The toolbar's read-out at `now`: the newest 5-hour number, from the account or from Claude during a turn.
    struct Readout {
        std::string text;      // "5h 93%"; "Usage" with no number, or once its window has reset
        std::string tooltip;
        bool alarm = false;    // near the limit, or at it
    };
    static constexpr const char* kWidestReadout = "5h 100%";
    Readout readout(std::time_t now) const;

    // The Usage view's text at `now` (reset countdowns are relative to it).
    std::string report(std::time_t now) const;

    // "5-hour", "weekly", ... for an engine window name.
    static std::string windowName(const std::string& window);

private:
    std::map<std::string, Window> windows_;
    std::string account_;
    std::string overage_;
    Tokens conversation_;
    Tokens earlier_;   // this IDE session's use before the current engine run
    Tokens base_;      // conversation_ when the current engine run started (a resumed conversation's earlier use)
    static Tokens minus(const Tokens& a, const Tokens& b);
    static void add(Tokens& to, const Tokens& more);
    AccountUsage accountUsage_;
    std::time_t accountFetched_ = 0;
    std::string accountError_;
    std::time_t accountErrorAt_ = 0;
};

} // namespace claudepanel
