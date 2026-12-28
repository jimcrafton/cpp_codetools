// UsageTracker: what the Claude panel's Usage view shows, from the sidecar's own messages.

#include <claudepanel/usage.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

class ClaudeUsageFixture : public ::testing::Test {
protected:
    static constexpr std::time_t kNow = 1765000000;
    // The shape of a real /api/oauth/usage answer (2026-12-15), trimmed; the numbers are made up.
    static constexpr const char* kAccountReply = R"({
     "five_hour": {"utilization": 94.0, "resets_at": "2025-12-06T07:00:00+00:00"},
     "seven_day": {"utilization": 70.0, "resets_at": "2025-12-08T06:00:00+00:00"},
     "seven_day_opus": null,
     "extra_usage": {"is_enabled": false, "monthly_limit": null, "used_credits": null, "credits_can_pay": "no"},
     "limits": [
      {"kind": "session", "group": "session", "percent": 94, "severity": "critical", "resets_at": "2025-12-06T07:00:00+00:00", "scope": null, "percent_precise": 93.3},
      {"kind": "weekly_all", "group": "weekly", "percent": 70, "severity": "normal", "resets_at": "2025-12-08T06:00:00+00:00", "scope": null, "percent_precise": 69.5},
      {"kind": "weekly_scoped", "group": "weekly", "percent": 0, "severity": "normal", "resets_at": "2025-12-08T06:00:00+00:00",
       "scope": {"model": {"id": null, "display_name": "Fable"}, "surface": null}, "percent_precise": 0.0, "scope_key": "fable"}
     ],
     "spend": {"used": {"amount_minor": 0, "currency": "USD", "exponent": 2}, "enabled": false},
     "seven_day_breakdown": {"rows": [
      {"key": "claude_code", "display_name": "Claude Code", "percent": 85},
      {"key": "chat", "display_name": "Chats", "percent": 15}
     ]}
    })";

    static claudepanel::SidecarEvent event(const std::string& line) {
        auto message = std::make_shared<mcp::JsonReply>();
        EXPECT_FALSE(json5::from_string(line, message->doc())) << line;
        const json5::value type = mcp::jget(message->doc(), "type");
        return {type.is_string() ? type.get_c_str() : "", line, message};
    }

    static bool has(const std::string& text, const std::string& needle) {
        return text.find(needle) != std::string::npos;
    }

    // The fake login's token in any form.
    static bool leaks(const std::string& text) {
        return text.find("FAKE-TOKEN") != std::string::npos;
    }
};

class ClaudeUsage : public ClaudeUsageFixture {};
class ClaudeAccountUsage : public ClaudeUsageFixture {};

} // namespace

TEST_F(ClaudeUsage, NothingReportedSaysSoAndExplainsWhy) {
    claudepanel::UsageTracker usage;
    const std::string report = usage.report(kNow);
    EXPECT_TRUE(has(report, "Account: not known yet")) << report;
    EXPECT_TRUE(has(report, "None reported yet")) << report;
    EXPECT_TRUE(has(report, "Pay-as-you-go: not reported")) << report;
    EXPECT_TRUE(has(report, "This conversation: 0 turns")) << report;
}

TEST_F(ClaudeUsage, EachWindowShowsItsUseAndResetCountdown) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"rateLimit","status":"allowed","window":"five_hour","utilization":0.62,"resetsAt":1765007800})"), kNow);
    usage.onEvent(event(R"({"type":"rateLimit","status":"allowed_warning","window":"seven_day","utilization":0.85,"resetsAt":1765259200})"), kNow);
    ASSERT_EQ(usage.windows().size(), 2u);
    const std::string report = usage.report(kNow);
    EXPECT_TRUE(has(report, "5-hour: 62% used")) << report;
    EXPECT_TRUE(has(report, "(in 2 h 10 min)")) << report;
    EXPECT_TRUE(has(report, "weekly: 85% used  (nearing the limit)")) << report;
    EXPECT_TRUE(has(report, "(in 3 d 0 h 0 min)")) << report;
    EXPECT_FALSE(has(report, "None reported yet")) << report;
}

TEST_F(ClaudeUsage, ALaterReportReplacesTheWindowAndALimitMarksIt) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"rateLimit","status":"allowed","window":"five_hour","utilization":0.5})"), kNow);
    usage.onEvent(event(R"({"type":"limitReached","window":"five_hour","resetsAt":1765003600})"), kNow + 60);
    const auto& w = usage.windows().at("five_hour");
    EXPECT_EQ(w.status, "rejected");
    EXPECT_DOUBLE_EQ(w.utilization, 0.5);   // kept: the limit message has no utilization
    EXPECT_EQ(w.resetsAt, 1765003600);
    EXPECT_TRUE(has(usage.report(kNow + 60), "5-hour: 50% used  LIMIT REACHED")) << usage.report(kNow + 60);
}

TEST_F(ClaudeUsage, APassedResetSaysSo) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"rateLimit","status":"allowed","window":"five_hour","utilization":0.1,"resetsAt":1764990000})"), kNow);
    EXPECT_TRUE(has(usage.report(kNow), "(passed)")) << usage.report(kNow);
}

TEST_F(ClaudeUsage, PayAsYouGoStateIsShownAndOverageIsNotAPlanWindow) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"rateLimit","status":"allowed","window":"five_hour","utilization":0.2,"overageStatus":"allowed"})"), kNow);
    usage.onEvent(event(R"({"type":"rateLimit","status":"allowed","window":"overage","overageStatus":"allowed"})"), kNow);
    const std::string report = usage.report(kNow);
    EXPECT_TRUE(has(report, "Pay-as-you-go: ON (your account reports it). This panel still stops at a limit.")) << report;
    EXPECT_FALSE(has(report, "pay-as-you-go: ")) << "overage is not listed as a plan window\n" << report;

    claudepanel::UsageTracker off;
    off.onEvent(event(R"({"type":"rateLimit","status":"allowed","window":"five_hour","overageStatus":"rejected"})"), kNow);
    EXPECT_TRUE(has(off.report(kNow), "Pay-as-you-go: off (rejected)")) << off.report(kNow);
}

TEST_F(ClaudeUsage, TokensAddUpPerTurnAndTheCostIsTheConversationsRunningTotal) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"account","auth":"login"})"), kNow);
    usage.onEvent(event(R"({"type":"started","conversationId":"a"})"), kNow);
    usage.onEvent(event(R"({"type":"turnEnd","usage":{"input_tokens":10,"output_tokens":5,"cache_read_input_tokens":1000,"cache_creation_input_tokens":200},"costUsdEstimate":0.01})"), kNow);
    usage.onEvent(event(R"({"type":"turnEnd","usage":{"input_tokens":3,"output_tokens":7,"cache_read_input_tokens":1500,"cache_creation_input_tokens":0},"costUsdEstimate":0.025})"), kNow);
    EXPECT_EQ(usage.conversation().input, 13);
    EXPECT_EQ(usage.conversation().output, 12);
    EXPECT_EQ(usage.conversation().cacheRead, 2500);
    EXPECT_EQ(usage.conversation().cacheWrite, 200);
    EXPECT_EQ(usage.conversation().turns, 2);
    EXPECT_DOUBLE_EQ(usage.conversation().costUsd, 0.025);

    // A new conversation starts at zero; the session keeps both.
    usage.openConversation({});
    usage.onEvent(event(R"({"type":"started","conversationId":"b"})"), kNow);
    usage.onEvent(event(R"({"type":"turnEnd","usage":{"input_tokens":4,"output_tokens":1},"costUsdEstimate":0.002})"), kNow);
    EXPECT_EQ(usage.conversation().turns, 1);
    EXPECT_EQ(usage.session().turns, 3);
    EXPECT_EQ(usage.session().input, 17);
    EXPECT_DOUBLE_EQ(usage.session().costUsd, 0.027);

    // A stored conversation reopened: its totals come back and its new use adds to them, and to the session's.
    claudepanel::UsageTracker::Tokens stored;
    stored.input = 100;
    stored.turns = 5;
    stored.costUsd = 0.5;
    stored.hasCost = true;
    claudepanel::UsageTracker resumed;
    resumed.openConversation(stored);
    resumed.onEvent(event(R"({"type":"started","conversationId":"c"})"), kNow);
    resumed.onEvent(event(R"({"type":"turnEnd","usage":{"input_tokens":4,"output_tokens":1},"costUsdEstimate":0.002})"), kNow);
    EXPECT_EQ(resumed.conversation().turns, 6);
    EXPECT_EQ(resumed.conversation().input, 104);
    EXPECT_DOUBLE_EQ(resumed.conversation().costUsd, 0.502);
    EXPECT_EQ(resumed.session().turns, 1);
    EXPECT_DOUBLE_EQ(resumed.session().costUsd, 0.002);

    const std::string report = usage.report(kNow);
    EXPECT_TRUE(has(report, "Account: your Claude Code login (subscription)")) << report;
    EXPECT_TRUE(has(report, "This IDE session:  3 turns; tokens: input 17, output 13, cache read 2,500, cache write 200")) << report;
    EXPECT_TRUE(has(report, "an estimate, not a bill; your subscription covers this use")) << report;
    EXPECT_TRUE(has(report, "this conversation $0.0020, this IDE session $0.0270")) << report;
}

TEST_F(ClaudeUsage, AnApiKeyIsNamedAsBilledToThatAccount) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"account","auth":"apiKey"})"), kNow);
    const std::string report = usage.report(kNow);
    EXPECT_TRUE(has(report, "an API key (billed to that API account)")) << report;
    EXPECT_FALSE(has(report, "subscription covers")) << report;
}

TEST_F(ClaudeAccountUsage, IsoTimesParseWithTheirOffset) {
    EXPECT_EQ(claudepanel::parseIsoTime("2025-12-06T07:00:00+00:00"), 1765004400);
    EXPECT_EQ(claudepanel::parseIsoTime("2025-12-06T07:00:00.754714+00:00"), 1765004400);
    EXPECT_EQ(claudepanel::parseIsoTime("2025-12-06T09:00:00+02:00"), 1765004400);
    EXPECT_EQ(claudepanel::parseIsoTime("2025-12-06T02:00:00-05:00"), 1765004400);
    EXPECT_EQ(claudepanel::parseIsoTime("2025-12-06T07:00:00Z"), 1765004400);
    EXPECT_EQ(claudepanel::parseIsoTime("soon"), 0);
    EXPECT_EQ(claudepanel::parseIsoTime(""), 0);
}

TEST_F(ClaudeAccountUsage, TheRealReplyShapeGivesEachLimitCreditsAndTheWeek) {
    claudepanel::AccountUsage usage;
    std::string error;
    ASSERT_TRUE(claudepanel::parseAccountUsage(kAccountReply, usage, error)) << error;
    ASSERT_EQ(usage.limits.size(), 3u);
    EXPECT_EQ(usage.limits[0].label, "Current session (5-hour)");
    EXPECT_DOUBLE_EQ(usage.limits[0].percent, 93.3);
    EXPECT_EQ(usage.limits[0].severity, "critical");
    EXPECT_EQ(usage.limits[0].resetsAt, 1765004400);
    EXPECT_EQ(usage.limits[1].label, "Weekly (all models)");
    EXPECT_EQ(usage.limits[2].label, "Weekly (Fable)");
    EXPECT_TRUE(usage.creditsKnown);
    EXPECT_FALSE(usage.creditsEnabled);
    EXPECT_EQ(usage.creditsUsed, "$0.00");
    ASSERT_EQ(usage.weekShares.size(), 2u);
    EXPECT_EQ(usage.weekShares[0].name, "Claude Code");
    EXPECT_EQ(usage.weekShares[0].percent, 85);
}

TEST_F(ClaudeAccountUsage, WithoutALimitsListTheWindowObjectsAreUsed) {
    claudepanel::AccountUsage usage;
    std::string error;
    ASSERT_TRUE(claudepanel::parseAccountUsage(
        R"({"five_hour":{"utilization":12.0,"resets_at":"2025-12-06T07:00:00+00:00"},"seven_day":{"utilization":40.0},"seven_day_opus":null})",
        usage, error));
    ASSERT_EQ(usage.limits.size(), 2u);
    EXPECT_EQ(usage.limits[0].label, "Current session (5-hour)");
    EXPECT_DOUBLE_EQ(usage.limits[0].percent, 12.0);
    EXPECT_EQ(usage.limits[1].label, "Weekly (all models)");
    EXPECT_EQ(usage.limits[1].resetsAt, 0);
    EXPECT_FALSE(usage.creditsKnown);
}

TEST_F(ClaudeAccountUsage, CreditsOnIsReadFromEitherPlace) {
    claudepanel::AccountUsage usage;
    std::string error;
    ASSERT_TRUE(claudepanel::parseAccountUsage(R"({"extra_usage":{"is_enabled":true}})", usage, error));
    EXPECT_TRUE(usage.creditsKnown && usage.creditsEnabled);
    ASSERT_TRUE(claudepanel::parseAccountUsage(R"({"spend":{"enabled":true,"used":{"amount_minor":1234,"currency":"USD","exponent":2}}})", usage, error));
    EXPECT_TRUE(usage.creditsKnown && usage.creditsEnabled);
    EXPECT_EQ(usage.creditsUsed, "$12.34");
}

TEST_F(ClaudeAccountUsage, NonsenseIsRefusedAndOddFieldsSkipped) {
    claudepanel::AccountUsage usage;
    std::string error;
    EXPECT_FALSE(claudepanel::parseAccountUsage("<html>busy</html>", usage, error));
    EXPECT_FALSE(claudepanel::parseAccountUsage("[1,2]", usage, error));
    ASSERT_TRUE(claudepanel::parseAccountUsage(
        R"({"limits":[3,"x",{"kind":"session","percent":"lots"}],"extra_usage":{"is_enabled":"maybe"},"seven_day_breakdown":{"rows":[{"percent":5}]}})",
        usage, error));
    ASSERT_EQ(usage.limits.size(), 1u);
    EXPECT_LT(usage.limits[0].percent, 0.0);
    EXPECT_FALSE(usage.creditsKnown);
    EXPECT_TRUE(usage.weekShares.empty());
}

TEST_F(ClaudeAccountUsage, TheReportLeadsWithTheAccountsNumbersAndKeepsThemThroughAFailure) {
    claudepanel::UsageTracker usage;
    EXPECT_TRUE(has(usage.report(kNow), "Not read yet: Refresh from account reads it.")) << usage.report(kNow);

    claudepanel::AccountUsage account;
    std::string error;
    ASSERT_TRUE(claudepanel::parseAccountUsage(kAccountReply, account, error));
    usage.setAccountUsage(account, kNow);
    std::string report = usage.report(kNow);
    EXPECT_TRUE(has(report, "Current session (5-hour): 93% used  NEAR THE LIMIT; resets ")) << report;
    EXPECT_TRUE(has(report, "(in 1 h 13 min)")) << report;
    EXPECT_TRUE(has(report, "Weekly (all models): 70% used; resets ")) << report;
    EXPECT_TRUE(has(report, "Usage credits (pay-as-you-go): OFF for your account - nothing is billed past the plan limits (used $0.00)")) << report;
    EXPECT_TRUE(has(report, "This week by product: Claude Code 85%, Chats 15%")) << report;
    EXPECT_EQ(usage.sessionUse(), "5-hour 93%");
    EXPECT_LT(report.find("Your account"), report.find("Reported by Claude during turns")) << report;

    usage.setAccountError("the account answered HTTP 500.", kNow + 60);
    report = usage.report(kNow + 60);
    EXPECT_TRUE(has(report, "Current session (5-hour): 93% used")) << "the last good numbers stay\n" << report;
    EXPECT_TRUE(has(report, "Last refresh failed at ")) << report;
    EXPECT_TRUE(has(report, "HTTP 500")) << report;

    usage.setAccountUsage(account, kNow + 120);
    EXPECT_FALSE(has(usage.report(kNow + 120), "Last refresh failed")) << usage.report(kNow + 120);
}

TEST_F(ClaudeAccountUsage, CreditsOnIsSaidPlainly) {
    claudepanel::UsageTracker usage;
    claudepanel::AccountUsage account;
    account.creditsKnown = true;
    account.creditsEnabled = true;
    usage.setAccountUsage(account, kNow);
    EXPECT_TRUE(has(usage.report(kNow), "Usage credits (pay-as-you-go): ON for your account - use past the plan limits can be billed"))
        << usage.report(kNow);
}

TEST_F(ClaudeAccountUsage, ReplyFilesGiveEachFailureItsOwnMessage) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("claude_usage_" + std::to_string(::GetTickCount64()));
    std::filesystem::create_directories(dir);
    auto reply = [&](const std::string& name, const std::string& text) {
        std::ofstream(dir / name, std::ios::binary) << text;
        return claudepanel::accountUsageFromFile(dir / name);
    };
    claudepanel::AccountFetch ok = reply("ok.json", kAccountReply);
    EXPECT_TRUE(ok.ok) << ok.error;
    EXPECT_EQ(ok.usage.limits.size(), 3u);

    claudepanel::AccountFetch refused = reply("401.json", "HTTP 401\n{\"error\":\"x\"}");
    EXPECT_FALSE(refused.ok);
    EXPECT_FALSE(refused.retryLater);
    EXPECT_TRUE(has(refused.error, "login was refused (HTTP 401)")) << refused.error;

    claudepanel::AccountFetch busy = reply("429.json", "HTTP 429\n");
    EXPECT_FALSE(busy.ok);
    EXPECT_TRUE(busy.retryLater);
    EXPECT_TRUE(has(busy.error, "HTTP 429")) << busy.error;

    claudepanel::AccountFetch down = reply("503.json", "HTTP 503\n");
    EXPECT_TRUE(down.retryLater);

    claudepanel::AccountFetch garbage = reply("garbage.json", "<html>oops</html>");
    EXPECT_FALSE(garbage.ok);
    EXPECT_TRUE(has(garbage.error, "not understood")) << garbage.error;

    claudepanel::AccountFetch missing = claudepanel::accountUsageFromFile(dir / "none.json");
    EXPECT_FALSE(missing.ok);
    EXPECT_TRUE(has(missing.error, "missing or empty")) << missing.error;

    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

TEST_F(ClaudeUsage, MalformedFieldsAreIgnored) {
    claudepanel::UsageTracker usage;
    usage.onEvent(event(R"({"type":"rateLimit","window":"five_hour","utilization":"lots","resetsAt":"soon"})"), kNow);
    usage.onEvent(event(R"({"type":"rateLimit","utilization":0.5})"), kNow);   // no window
    usage.onEvent(event(R"({"type":"turnEnd","usage":"none","costUsdEstimate":null})"), kNow);
    ASSERT_EQ(usage.windows().size(), 1u);
    EXPECT_LT(usage.windows().at("five_hour").utilization, 0.0);
    EXPECT_EQ(usage.windows().at("five_hour").resetsAt, 0);
    EXPECT_EQ(usage.conversation().turns, 1);
    EXPECT_EQ(usage.conversation().input, 0);
    EXPECT_FALSE(usage.conversation().hasCost);
    EXPECT_TRUE(has(usage.report(kNow), "5-hour: use not reported")) << usage.report(kNow);
}

// ---- the login token stays private ----

namespace {

// CLAUDE_CONFIG_DIR at a folder of its own, with a credentials file holding kToken.
class FakeLogin {
public:
    static constexpr const char* kToken = "sk-ant-oat01-FAKE-TOKEN-for-codetools-tests-1234567890";

    explicit FakeLogin(bool expired) {
        dir_ = std::filesystem::temp_directory_path() / ("claude_login_" + std::to_string(::GetTickCount64()));
        std::filesystem::create_directories(dir_);
        const long long expires = (static_cast<long long>(std::time(nullptr)) + (expired ? -3600 : 3600)) * 1000;
        std::ofstream(dir_ / ".credentials.json", std::ios::binary)
            << "{\"claudeAiOauth\":{\"accessToken\":\"" << kToken << "\",\"refreshToken\":\"" << kToken
            << "-refresh\",\"expiresAt\":" << expires << "}}";
        ::SetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", dir_.wstring().c_str());
    }
    ~FakeLogin() {
        ::SetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", nullptr);
        std::error_code ignored;
        std::filesystem::remove_all(dir_, ignored);
    }

private:
    std::filesystem::path dir_;
};

} // namespace

TEST_F(ClaudeAccountUsage, TheTokenIsSentOnlyInItsHeaderAndNoErrorTextHoldsIt) {
    FakeLogin login(false);
    struct Answer {
        int status;
        bool answered;
    };
    for (const Answer answer : {Answer{401, true}, Answer{403, true}, Answer{429, true}, Answer{500, true}, Answer{200, true},
                                Answer{0, false}}) {
        std::wstring sentHeaders;
        // A hostile or broken server that echoes the request back in its body.
        const claudepanel::AccountFetch result = claudepanel::fetchAccountUsage(
            [&](const std::wstring& headers, int& status, std::string& body, unsigned long& error) {
                sentHeaders = headers;
                status = answer.status;
                body = "<html>echo: " + std::filesystem::path(headers).u8string() + "</html>";
                error = 12029;
                return answer.answered;
            });
        EXPECT_NE(sentHeaders.find(L"Authorization: Bearer sk-ant-oat01-FAKE-TOKEN"), std::wstring::npos);
        EXPECT_FALSE(result.ok) << answer.status;
        EXPECT_FALSE(result.error.empty()) << answer.status;
        EXPECT_FALSE(leaks(result.error)) << answer.status << ": " << result.error;

        claudepanel::UsageTracker usage;
        usage.setAccountError(result.error, kNow);
        EXPECT_FALSE(leaks(usage.report(kNow))) << usage.report(kNow);
    }
}

TEST_F(ClaudeAccountUsage, AnExpiredTokenIsNeverSentOrShown) {
    FakeLogin login(true);
    bool called = false;
    const claudepanel::AccountFetch result = claudepanel::fetchAccountUsage(
        [&](const std::wstring&, int&, std::string&, unsigned long&) {
            called = true;
            return false;
        });
    EXPECT_FALSE(called) << "an expired token must not be sent";
    EXPECT_NE(result.error.find("expired"), std::string::npos) << result.error;
    EXPECT_FALSE(leaks(result.error)) << result.error;
}
TEST_F(ClaudeAccountUsage, TheReadoutIsTheNewestFiveHourNumberUntilItsWindowResets) {
    claudepanel::UsageTracker usage;
    EXPECT_EQ(usage.readout(kNow).text, "Usage");
    EXPECT_TRUE(has(usage.readout(kNow).tooltip, "not read yet")) << usage.readout(kNow).tooltip;

    claudepanel::AccountUsage account;
    std::string error;
    ASSERT_TRUE(claudepanel::parseAccountUsage(kAccountReply, account, error));
    usage.setAccountUsage(account, kNow);
    EXPECT_EQ(usage.readout(kNow).text, "5h 93%");
    EXPECT_TRUE(usage.readout(kNow).alarm);
    EXPECT_TRUE(has(usage.readout(kNow).tooltip, "93% of the 5-hour limit; resets ")) << usage.readout(kNow).tooltip;

    // A weekly window is another number; a later 5-hour one replaces the account's.
    const std::string resets = ",\"resetsAt\":" + std::to_string(kNow + 3600) + "}";
    usage.onEvent(event("{\"type\":\"rateLimit\",\"window\":\"seven_day\",\"status\":\"allowed\",\"utilization\":0.4" + resets), kNow + 10);
    EXPECT_EQ(usage.readout(kNow + 10).text, "5h 93%");
    usage.onEvent(event("{\"type\":\"rateLimit\",\"window\":\"five_hour\",\"status\":\"allowed\",\"utilization\":0.02" + resets), kNow + 20);
    EXPECT_EQ(usage.readout(kNow + 20).text, "5h 2%");
    EXPECT_FALSE(usage.readout(kNow + 20).alarm);
    usage.onEvent(event("{\"type\":\"limitReached\",\"window\":\"five_hour\"" + resets), kNow + 30);
    EXPECT_EQ(usage.readout(kNow + 30).text, "5h 100%");
    EXPECT_TRUE(usage.readout(kNow + 30).alarm);

    EXPECT_EQ(usage.readout(kNow + 3600).text, "Usage") << "that window is over";
    EXPECT_FALSE(usage.readout(kNow + 3600).alarm);
    EXPECT_TRUE(has(usage.readout(kNow + 3600).tooltip, "has reset")) << usage.readout(kNow + 3600).tooltip;
}
