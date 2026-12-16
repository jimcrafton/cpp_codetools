#include <claudepanel/account_usage.h>

#include <mcp/json.h>

#include <windows.h>
#include <winhttp.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace claudepanel {

namespace {

std::string str(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_string() ? v.get_c_str() : std::string();
}

double num(const json5::value& object, const char* key, double fallback) {
    const json5::value v = mcp::jget(object, key);
    return v.is_number() ? v.get<double>() : fallback;
}

std::string limitLabel(const json5::value& limit) {
    const std::string kind = str(limit, "kind");
    if (kind == "session") {
        return "Current session (5-hour)";
    }
    if (kind == "weekly_all") {
        return "Weekly (all models)";
    }
    if (kind == "weekly_scoped") {
        const std::string model = str(mcp::jget(mcp::jget(limit, "scope"), "model"), "display_name");
        return "Weekly (" + (model.empty() ? str(limit, "scope_key") : model) + ")";
    }
    return kind.empty() ? "Limit" : kind;
}

// The older per-window objects, used when there is no "limits" list.
void addWindow(const json5::value& root, const char* key, const char* label, AccountUsage& out) {
    const json5::value w = mcp::jget(root, key);
    if (!w.is_object()) {
        return;
    }
    AccountUsage::Limit limit;
    limit.label = label;
    limit.percent = num(w, "utilization", -1.0);
    limit.resetsAt = parseIsoTime(str(w, "resets_at"));
    out.limits.push_back(limit);
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

AccountFetch fromReply(int status, const std::string& body) {
    AccountFetch result;
    if (status == 401 || status == 403) {
        result.error = "your Claude Code login was refused (HTTP " + std::to_string(status) +
                       "). It renews the next time Claude runs; or run claude and sign in again.";
        return result;
    }
    if (status == 429) {
        result.error = "the account asked to be asked less often (HTTP 429); trying again later.";
        result.retryLater = true;
        return result;
    }
    if (status != 200) {
        result.error = "the account answered HTTP " + std::to_string(status) + ".";
        result.retryLater = status >= 500;
        return result;
    }
    std::string error;
    if (!parseAccountUsage(body, result.usage, error)) {
        result.error = "the account's answer was not understood: " + error;
        return result;
    }
    result.ok = true;
    return result;
}

std::wstring widen(const std::string& s) {
    return std::wstring(s.begin(), s.end());   // ASCII header values
}

} // namespace

std::int64_t parseIsoTime(const std::string& text) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) {
        return 0;
    }
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = mi;
    t.tm_sec = s;
    std::int64_t when = static_cast<std::int64_t>(_mkgmtime(&t));
    if (when < 0) {
        return 0;
    }
    // A "+hh:mm" / "-hh:mm" offset after the seconds (and any fraction).
    const std::size_t tee = text.find('T');
    const std::size_t sign = text.find_first_of("+-", tee);
    if (sign != std::string::npos) {
        int oh = 0, om = 0;
        if (std::sscanf(text.c_str() + sign + 1, "%d:%d", &oh, &om) == 2) {
            const std::int64_t offset = (oh * 60 + om) * 60;
            when += text[sign] == '+' ? -offset : offset;
        }
    }
    return when;
}

bool parseAccountUsage(const std::string& json, AccountUsage& out, std::string& error) {
    json5::document doc;
    if (json5::from_string(json, doc) || !doc.is_object()) {
        error = "not a JSON object";
        return false;
    }
    out = AccountUsage();
    const json5::value limits = mcp::jget(doc, "limits");
    if (limits.is_array()) {
        for (const json5::value& l : json5::array_view(limits)) {
            if (!l.is_object()) {
                continue;
            }
            AccountUsage::Limit limit;
            limit.label = limitLabel(l);
            limit.percent = num(l, "percent_precise", num(l, "percent", -1.0));
            limit.severity = str(l, "severity");
            limit.resetsAt = parseIsoTime(str(l, "resets_at"));
            out.limits.push_back(limit);
        }
    }
    if (out.limits.empty()) {
        addWindow(doc, "five_hour", "Current session (5-hour)", out);
        addWindow(doc, "seven_day", "Weekly (all models)", out);
        addWindow(doc, "seven_day_opus", "Weekly (Opus)", out);
        addWindow(doc, "seven_day_sonnet", "Weekly (Sonnet)", out);
    }

    const json5::value extra = mcp::jget(doc, "extra_usage");
    if (extra.is_object() && mcp::jget(extra, "is_enabled").is_boolean()) {
        out.creditsKnown = true;
        out.creditsEnabled = mcp::jget(extra, "is_enabled").get_bool();
    }
    const json5::value spend = mcp::jget(doc, "spend");
    if (spend.is_object()) {
        if (!out.creditsKnown && mcp::jget(spend, "enabled").is_boolean()) {
            out.creditsKnown = true;
            out.creditsEnabled = mcp::jget(spend, "enabled").get_bool();
        }
        const json5::value used = mcp::jget(spend, "used");
        const double minor = num(used, "amount_minor", -1.0);
        if (minor >= 0.0) {
            const double amount = minor / std::pow(10.0, num(used, "exponent", 2.0));
            const std::string currency = str(used, "currency");
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%s%.2f", currency == "USD" || currency.empty() ? "$" : (currency + " ").c_str(), amount);
            out.creditsUsed = buffer;
        }
    }

    const json5::value rows = mcp::jget(mcp::jget(doc, "seven_day_breakdown"), "rows");
    if (rows.is_array()) {
        for (const json5::value& r : json5::array_view(rows)) {
            const std::string name = str(r, "display_name");
            if (!name.empty()) {
                out.weekShares.push_back({name, static_cast<int>(num(r, "percent", 0.0))});
            }
        }
    }
    return true;
}

std::filesystem::path credentialsPath() {
    wchar_t buffer[MAX_PATH * 2] = {};
    if (::GetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", buffer, static_cast<DWORD>(std::size(buffer))) > 0) {
        return std::filesystem::path(buffer) / ".credentials.json";
    }
    if (::GetEnvironmentVariableW(L"USERPROFILE", buffer, static_cast<DWORD>(std::size(buffer))) > 0) {
        return std::filesystem::path(buffer) / ".claude" / ".credentials.json";
    }
    return {};
}

namespace {

bool winHttpGet(const std::wstring& headers, int& status, std::string& body, unsigned long& error) {
    status = 0;
    HINTERNET session = ::WinHttpOpen(L"codetools-ide", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        error = ::GetLastError();
        return false;
    }
    ::WinHttpSetTimeouts(session, 5000, 5000, 10000, 10000);
    HINTERNET connect = ::WinHttpConnect(session, L"api.anthropic.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = connect == nullptr ? nullptr
                                           : ::WinHttpOpenRequest(connect, L"GET", L"/api/oauth/usage", nullptr,
                                                                  WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                                  WINHTTP_FLAG_SECURE);
    if (request != nullptr &&
        ::WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        ::WinHttpReceiveResponse(request, nullptr)) {
        DWORD code = 0;
        DWORD size = sizeof(code);
        ::WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                              &code, &size, WINHTTP_NO_HEADER_INDEX);
        status = static_cast<int>(code);
        for (;;) {
            DWORD available = 0;
            if (!::WinHttpQueryDataAvailable(request, &available) || available == 0 || body.size() > (4u << 20)) {
                break;
            }
            std::string chunk(available, '\0');
            DWORD read = 0;
            if (!::WinHttpReadData(request, chunk.data(), available, &read) || read == 0) {
                break;
            }
            body.append(chunk.data(), read);
        }
    }
    error = ::GetLastError();
    if (request != nullptr) {
        ::WinHttpCloseHandle(request);
    }
    if (connect != nullptr) {
        ::WinHttpCloseHandle(connect);
    }
    ::WinHttpCloseHandle(session);
    return status != 0;
}

} // namespace

AccountFetch fetchAccountUsage(const UsageTransport& transport) {
    AccountFetch result;
    const std::filesystem::path path = credentialsPath();
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        result.error = "no Claude Code login found (" + path.u8string() + "). With an API key there is no plan usage to show.";
        return result;
    }
    json5::document creds;
    if (json5::from_string(readFile(path), creds)) {
        result.error = "Claude Code's credentials file could not be read.";
        return result;
    }
    const json5::value oauth = mcp::jget(creds, "claudeAiOauth");
    const std::string token = str(oauth, "accessToken");
    if (token.empty()) {
        result.error = "no Claude Code login token found. With an API key there is no plan usage to show.";
        return result;
    }
    const double expiresMs = num(oauth, "expiresAt", 0.0);
    if (expiresMs > 0.0 && expiresMs / 1000.0 < static_cast<double>(std::time(nullptr))) {
        result.error = "your Claude Code login token has expired. It renews the next time Claude runs (send a prompt, "
                       "or run claude).";
        return result;
    }
    const std::wstring headers = L"Authorization: Bearer " + widen(token) +
                                 L"\r\nanthropic-beta: oauth-2025-04-20\r\nAccept: application/json\r\n";
    int status = 0;
    std::string body;
    unsigned long error = 0;
    const bool answered = transport ? transport(headers, status, body, error) : winHttpGet(headers, status, body, error);
    if (!answered || status == 0) {
        result.error = "could not reach api.anthropic.com (error " + std::to_string(error) + ").";
        result.retryLater = true;
        return result;
    }
    return fromReply(status, body);
}
AccountFetch accountUsageFromFile(const std::filesystem::path& file) {
    std::string text = readFile(file);
    int status = 200;
    if (text.rfind("HTTP ", 0) == 0) {
        status = std::atoi(text.c_str() + 5);
        const std::size_t eol = text.find('\n');
        text = eol == std::string::npos ? std::string() : text.substr(eol + 1);
    }
    if (text.empty() && status == 200) {
        AccountFetch result;
        result.error = "the test reply file is missing or empty: " + file.string();
        return result;
    }
    return fromReply(status, text);
}

} // namespace claudepanel
