// The user's plan usage as their Claude account reports it: the same request Claude Code's /usage makes
// (GET https://api.anthropic.com/api/oauth/usage with the Claude Code login's token). Not a documented API: every field
// is optional and anything unexpected is skipped. Read-only; uses no model and no plan usage.
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace claudepanel {

struct AccountUsage {
    struct Limit {
        std::string label;             // "Current session (5-hour)", "Weekly (all models)", "Weekly (Fable)"
        double percent = -1.0;         // 0..100; -1 when not given
        std::string severity;          // normal, warning, critical
        std::int64_t resetsAt = 0;     // unix seconds
    };
    struct Share {
        std::string name;              // "Claude Code", "Chats"
        int percent = 0;               // of this week's use
    };

    std::vector<Limit> limits;
    bool creditsKnown = false;
    bool creditsEnabled = false;       // usage credits (pay-as-you-go) on for the account
    std::string creditsUsed;           // "$0.00", when given
    std::vector<Share> weekShares;
};

// False, with error, when json is not an object. Unknown or missing fields are skipped.
bool parseAccountUsage(const std::string& json, AccountUsage& out, std::string& error);

// "2026-12-16T03:59:59.754714+00:00" -> unix seconds; 0 when it does not parse.
std::int64_t parseIsoTime(const std::string& text);

struct AccountFetch {
    bool ok = false;
    bool retryLater = false;           // 429 or a network error: try again after a back-off
    AccountUsage usage;
    std::string error;                 // for the user, when !ok
};

// Claude Code's credentials file: CLAUDE_CONFIG_DIR, else %USERPROFILE%\.claude, then .credentials.json.
std::filesystem::path credentialsPath();

// One GET of the usage endpoint with these request headers: fills status and body, or returns false with a Win32 error
// when nothing came back. The default is WinHTTP to api.anthropic.com; tests pass their own.
using UsageTransport = std::function<bool(const std::wstring& headers, int& status, std::string& body, unsigned long& error)>;

// Blocking (seconds at most): reads the login token from credentialsPath() and makes the request. Never refreshes or
// writes the token; an expired one is reported (Claude Code refreshes it the next time it runs). No error text ever
// holds the token or the reply body.
AccountFetch fetchAccountUsage(const UsageTransport& transport = {});

// Tests: the reply read from a file instead (its first line "HTTP <code>" may precede the JSON).
AccountFetch accountUsageFromFile(const std::filesystem::path& file);

} // namespace claudepanel
