// GUI tests of the IDE's Claude panel against the fake sidecar (unittests/fake_sidecar.cpp): no engine, no account,
// nothing spent. Each test types into the panel's input and checks the conversation, the banner, the colours and the
// status-bar item for one case (docs/ide-claude-panel-plan.md §3, §5a): a limit stops, disables the input and refuses
// the next prompt; pay-as-you-go stops until restart; a paid-usage offer is refused; pay-as-you-go being on is warned
// about; Stop and New conversation work.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class ClaudeFolder {
public:
    ClaudeFolder() {
        path_ = fs::temp_directory_path() / ("codetools_gui_claude_" + std::to_string(::GetTickCount64()));
        fs::create_directories(path_ / "project");
    }
    ~ClaudeFolder() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    fs::path project() const { return path_ / "project"; }
    fs::path session() const { return path_ / "session.json5"; }
    // What the IDE reads as the account's usage answer: tests never reach the real account.
    fs::path accountReply() const { return path_ / "account_reply.json"; }
    void setAccountReply(const std::string& text) const { std::ofstream(accountReply(), std::ios::binary) << text; }

private:
    fs::path path_;
};

std::string uniquePipe(const char* kind) {
    return std::string("\\\\.\\pipe\\codetools-guitest-claude-") + kind + "-" + std::to_string(::GetCurrentProcessId()) + "-" +
           std::to_string(::GetTickCount64());
}

// MCP on (Claude refuses to start without it), on a pipe of its own so a codetools the user has open is left alone.
guitest::App launchWithFake(const ClaudeFolder& folder, const std::string& scenario, std::vector<std::string> extra = {}) {
    std::vector<std::string> args{ folder.project().string(), "--session", folder.session().string(), "--mcp-pipe",
                                   uniquePipe("fake"), "--claude-sidecar", FAKE_SIDECAR_EXE, "--claude-scenario", scenario,
                                   "--claude-account-reply", folder.accountReply().string() };
    args.insert(args.end(), extra.begin(), extra.end());
    return guitest::App(CODETOOLS_EXE, args);
}

bool waitFor(std::chrono::milliseconds timeout, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (done()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(100);
    }
    return false;
}

std::string unquoted(std::string value) {
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

std::string output(guitest::App& app) {
    return app.textOf("outputText");
}

std::string conversation(guitest::App& app) {
    return app.textOf("claudeConversation");
}

std::string claudeStatus(guitest::App& app) {
    return unquoted(app.property("statusClaude", "text"));
}

std::string labelText(guitest::App& app, const std::string& name) {
    return unquoted(app.property(name, "text"));
}

bool shown(guitest::App& app, const std::string& name) {
    try {
        const guitest::ScreenRect box = app.find(name);
        return box.visible && box.w > 0 && box.h > 0;
    } catch (const std::exception&) {
        return false;
    }
}

bool conversationShows(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(20), [&]() { return conversation(app).find(needle) != std::string::npos; });
}

bool outputShows(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(20), [&]() { return output(app).find(needle) != std::string::npos; });
}

bool statusShows(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(20), [&]() { return claudeStatus(app).find(needle) != std::string::npos; });
}

// Claude > Open Panel, then waits for the input.
void openPanel(guitest::App& app) {
    app.chooseMenuItem("menuBar", "Claude", "Open Panel");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeInput"); })) << "the Claude panel never showed";
}

// Types `prompt` into the panel's input and presses Enter.
void send(guitest::App& app, const std::wstring& prompt) {
    app.click("claudeInput");
    app.type(prompt);
    app.key(VK_RETURN);
}

// The Error roles' defaults (uicolormanager.cpp), light and dark.
bool isErrorBackground(unsigned rgb) {
    return rgb == 0xFDE7E9u || rgb == 0x5C1E22u;
}

// A stopped panel: banner up, header in the error colour, input refusing text, the next prompt never sent.
void expectStoppedPanel(guitest::App& app, unsigned headerBefore) {
    EXPECT_TRUE(shown(app, "claudeBanner"));
    const unsigned header = app.colorOf("claudeHeader");
    EXPECT_NE(header, headerBefore);
    EXPECT_TRUE(isErrorBackground(header)) << std::hex << header;

    const std::string before = conversation(app);
    send(app, L"second");
    ::Sleep(500);
    EXPECT_EQ(app.textOf("claudeInput").find("second"), std::string::npos) << "the input should not take text while stopped";
    EXPECT_EQ(conversation(app).find("You:\nsecond"), std::string::npos) << conversation(app);
    EXPECT_EQ(output(app).find("You: second"), std::string::npos) << output(app);
}

} // namespace

TEST(CodetoolsClaudeGui, EnterSendsAndTheAnswerStreamsIntoThePanel) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(app.focusedName(), "claudeInput") << "Open Panel should put the keyboard in the input";

    send(app, L"hello there");
    ASSERT_TRUE(conversationShows(app, "Hello from the fake."))
        << "conversation: " << conversation(app) << "\ninput: " << app.textOf("claudeInput") << "\noutput: " << output(app);
    const std::string text = conversation(app);
    EXPECT_NE(text.find("You:\nhello there"), std::string::npos) << text;
    EXPECT_NE(text.find("Claude:\nHello from the fake."), std::string::npos) << text;
    EXPECT_EQ(app.textOf("claudeInput"), "") << "the input should be emptied once sent";
    EXPECT_FALSE(shown(app, "claudeBanner"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return output(app).find("turn done") != std::string::npos; })) << output(app);
}

TEST(CodetoolsClaudeGui, ShiftEnterAddsALineInsteadOfSending) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("claudeInput");
    app.type(L"one");
    app.key(VK_RETURN, false, true);
    app.type(L"two");
    ::Sleep(300);
    EXPECT_EQ(app.textOf("claudeInput"), "one\ntwo");
    EXPECT_EQ(conversation(app).find("You:"), std::string::npos) << conversation(app);
}

TEST(CodetoolsClaudeGui, StopEndsARunningTurn) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "slowTurn");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"think");
    ASSERT_TRUE(conversationShows(app, "thinking...")) << conversation(app);
    EXPECT_TRUE(statusShows(app, "working")) << claudeStatus(app);
    app.click("claudeStopButton");
    EXPECT_TRUE(conversationShows(app, "[stopped]")) << conversation(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }))
        << claudeStatus(app);
}

TEST(CodetoolsClaudeGui, NewConversationClearsThePanel) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(conversationShows(app, "Hello from the fake.")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }));
    app.click("claudeNewButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return conversation(app).empty(); })) << conversation(app);
    send(app, L"again");
    EXPECT_TRUE(conversationShows(app, "You:\nagain")) << conversation(app);
    EXPECT_TRUE(conversationShows(app, "Hello from the fake.")) << conversation(app);
}

TEST(CodetoolsClaudeGui, ALimitSwitchesThePanelToTheLimitSchemeAndRefusesTheNextPrompt) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "limit");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    const unsigned headerBefore = app.colorOf("claudeHeader");
    send(app, L"first");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeBanner"); })) << conversation(app);
    EXPECT_EQ(labelText(app, "claudeBannerTitle"), "Claude usage limit reached. Nothing more is being sent.");
    const std::string detail = labelText(app, "claudeBannerDetail");
    EXPECT_NE(detail.find("Limit: 5-hour."), std::string::npos) << detail;
    EXPECT_NE(detail.find("Resets: "), std::string::npos) << detail;
    EXPECT_NE(detail.find("never continues on paid usage"), std::string::npos) << detail;
    EXPECT_TRUE(shown(app, "claudeTryAgainButton"));
    EXPECT_TRUE(statusShows(app, "LIMIT REACHED, resets ")) << claudeStatus(app);
    EXPECT_TRUE(outputShows(app, "Claude usage limit reached. Nothing more is being sent.")) << output(app);
    expectStoppedPanel(app, headerBefore);
}

TEST(CodetoolsClaudeGui, TryAgainAfterALimitIsTheUsersChoiceAndStopsAgainIfTheLimitHolds) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "limit");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTryAgainButton"); }));

    app.click("claudeTryAgainButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "claudeBanner"); }));
    EXPECT_TRUE(conversationShows(app, "You cleared the limit.")) << conversation(app);
    // The fake still reports the limit: the next prompt stops the panel again.
    send(app, L"second");
    EXPECT_TRUE(conversationShows(app, "You:\nsecond")) << conversation(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeBanner"); }));
    EXPECT_TRUE(statusShows(app, "LIMIT REACHED")) << claudeStatus(app);
}

TEST(CodetoolsClaudeGui, PayAsYouGoUsageStopsThePanelUntilRestartWithNoWayToContinue) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "paid");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    const unsigned headerBefore = app.colorOf("claudeHeader");
    send(app, L"first");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeBanner"); })) << conversation(app);
    EXPECT_EQ(labelText(app, "claudeBannerTitle"), "STOPPED: the engine reported pay-as-you-go usage.");
    const std::string detail = labelText(app, "claudeBannerDetail");
    EXPECT_NE(detail.find("Claude Usage panel"), std::string::npos) << detail;
    EXPECT_NE(detail.find("until the IDE restarts"), std::string::npos) << detail;
    EXPECT_FALSE(shown(app, "claudeTryAgainButton")) << "paid usage must offer no way to continue";
    EXPECT_TRUE(statusShows(app, "STOPPED - pay-as-you-go")) << claudeStatus(app);
    expectStoppedPanel(app, headerBefore);

    // New conversation does not clear it either.
    app.click("claudeNewButton");
    ::Sleep(300);
    EXPECT_TRUE(shown(app, "claudeBanner"));
    EXPECT_TRUE(statusShows(app, "STOPPED - pay-as-you-go")) << claudeStatus(app);
}

TEST(CodetoolsClaudeGui, AnOfferOfPaidUsageIsRefusedAndStopsThePanel) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "offer");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    const unsigned headerBefore = app.colorOf("claudeHeader");
    send(app, L"first");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeBanner"); })) << conversation(app);
    EXPECT_EQ(labelText(app, "claudeBannerTitle"), "Claude usage limit reached: paid usage refused.");
    EXPECT_NE(labelText(app, "claudeBannerDetail").find("This panel refused; nothing more is sent."), std::string::npos);
    expectStoppedPanel(app, headerBefore);
}

TEST(CodetoolsClaudeGui, PayAsYouGoBeingOnShowsARedLineThatStays) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "overageOn");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");

    ASSERT_TRUE(conversationShows(app, "Hello from the fake.")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeOverageLine"); }));
    EXPECT_NE(labelText(app, "claudeOverageLine").find("pay-as-you-go is ON"), std::string::npos);
    EXPECT_FALSE(shown(app, "claudeBanner")) << "available pay-as-you-go is warned about, not a stop";
    EXPECT_TRUE(statusShows(app, "5-hour limit 20%")) << claudeStatus(app);
}

TEST(CodetoolsClaudeGui, NearingALimitShowsTheWarningLine) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "warn");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeWarningLine"); }));
    EXPECT_NE(labelText(app, "claudeWarningLine").find("5-hour limit 85% used"), std::string::npos)
        << labelText(app, "claudeWarningLine");
    EXPECT_FALSE(shown(app, "claudeBanner"));
}

TEST(CodetoolsClaudeGui, TheUsageButtonShowsLimitsPayAsYouGoAndTokens) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "overageOn");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return output(app).find("turn done") != std::string::npos; }))
        << output(app);

    app.click("claudeUsageButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeUsageText"); }));
    const std::string usage = app.textOf("claudeUsageText");
    EXPECT_NE(usage.find("Account: your Claude Code login (subscription)"), std::string::npos) << usage;
    EXPECT_NE(usage.find("5-hour: 20% used"), std::string::npos) << usage;
    EXPECT_NE(usage.find("Pay-as-you-go: ON"), std::string::npos) << usage;
    EXPECT_NE(usage.find("This conversation: 1 turn; tokens: input 12, output 5, cache read 3,000, cache write 400"),
              std::string::npos) << usage;
    EXPECT_NE(usage.find("this conversation $0.0123"), std::string::npos) << usage;
    EXPECT_NE(usage.find("your subscription covers this use"), std::string::npos) << usage;
}

TEST(CodetoolsClaudeGui, ClickingTheStatusBarItemOpensUsage) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "limit");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(statusShows(app, "LIMIT REACHED")) << claudeStatus(app);

    app.click("statusClaude");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeUsageText"); }));
    const std::string usage = app.textOf("claudeUsageText");
    EXPECT_NE(usage.find("LIMIT REACHED"), std::string::npos) << usage;
    EXPECT_NE(usage.find("resets "), std::string::npos) << usage;
}

namespace {

// The shape of a real account answer (2026-12-15); the numbers are made up.
std::string accountReply(bool creditsOn) {
    return std::string(R"({
 "limits": [
  {"kind": "session", "percent": 94, "percent_precise": 93.3, "severity": "critical", "resets_at": "2030-01-01T05:00:00+00:00"},
  {"kind": "weekly_all", "percent": 70, "percent_precise": 69.5, "severity": "normal", "resets_at": "2030-01-03T06:00:00+00:00"}
 ],
 "extra_usage": {"is_enabled": )") + (creditsOn ? "true" : "false") + R"(},
 "spend": {"used": {"amount_minor": 0, "currency": "USD", "exponent": 2}},
 "seven_day_breakdown": {"rows": [{"display_name": "Claude Code", "percent": 85}, {"display_name": "Chats", "percent": 15}]}
})";
}

std::string usageText(guitest::App& app) {
    return app.textOf("claudeUsageText");
}

bool usageShows(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(15), [&]() { return usageText(app).find(needle) != std::string::npos; });
}

void openUsage(guitest::App& app) {
    app.chooseMenuItem("menuBar", "View", "Claude Usage");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeUsageText"); }));
}

} // namespace

TEST(CodetoolsClaudeGui, OpeningUsageReadsTheAccountWithoutSendingAPrompt) {
    ClaudeFolder folder;
    folder.setAccountReply(accountReply(false));
    guitest::App app = launchWithFake(folder, "normal");
    openUsage(app);
    ASSERT_FALSE(HasFatalFailure());

    ASSERT_TRUE(usageShows(app, "Current session (5-hour): 93% used  NEAR THE LIMIT; resets ")) << usageText(app);
    const std::string text = usageText(app);
    EXPECT_NE(text.find("Weekly (all models): 70% used"), std::string::npos) << text;
    EXPECT_NE(text.find("Usage credits (pay-as-you-go): OFF for your account - nothing is billed past the plan limits"),
              std::string::npos) << text;
    EXPECT_NE(text.find("This week by product: Claude Code 85%, Chats 15%"), std::string::npos) << text;
    EXPECT_NE(labelText(app, "claudeUsageNote").find("Your account, read at "), std::string::npos);
    EXPECT_TRUE(statusShows(app, "5-hour 93%")) << claudeStatus(app);
    EXPECT_EQ(output(app).find("You:"), std::string::npos) << "reading usage must not send anything to Claude\n" << output(app);
    EXPECT_EQ(output(app).find("Claude: starting"), std::string::npos) << output(app);
}

TEST(CodetoolsClaudeGui, RefreshFromAccountReadsAgainAndAFailureKeepsTheLastNumbers) {
    ClaudeFolder folder;
    folder.setAccountReply(accountReply(false));
    guitest::App app = launchWithFake(folder, "normal");
    openUsage(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(usageShows(app, "93% used")) << usageText(app);

    folder.setAccountReply("HTTP 429\n");
    app.click("claudeUsageRefreshButton");
    ASSERT_TRUE(usageShows(app, "Last refresh failed at ")) << usageText(app);
    const std::string text = usageText(app);
    EXPECT_NE(text.find("HTTP 429"), std::string::npos) << text;
    EXPECT_NE(text.find("Current session (5-hour): 93% used"), std::string::npos) << "the last good numbers stay\n" << text;
    EXPECT_EQ(labelText(app, "claudeUsageNote"), "Could not read your account; see below.");

    folder.setAccountReply(accountReply(false));
    app.click("claudeUsageRefreshButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return usageText(app).find("Last refresh failed") == std::string::npos; }))
        << usageText(app);
}

TEST(CodetoolsClaudeGui, AnExpiredOrRefusedLoginIsExplained) {
    ClaudeFolder folder;
    folder.setAccountReply("HTTP 401\n{}");
    guitest::App app = launchWithFake(folder, "normal");
    openUsage(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(usageShows(app, "login was refused (HTTP 401)")) << usageText(app);
    EXPECT_NE(usageText(app).find("Not read yet"), std::string::npos) << usageText(app);
}

TEST(CodetoolsClaudeGui, AccountCreditsOnShowsTheRedLineInTheClaudePanel) {
    ClaudeFolder folder;
    folder.setAccountReply(accountReply(true));
    guitest::App app = launchWithFake(folder, "normal");
    openUsage(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(usageShows(app, "Usage credits (pay-as-you-go): ON for your account - use past the plan limits can be billed"))
        << usageText(app);

    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeOverageLine"); }));
    EXPECT_NE(labelText(app, "claudeOverageLine").find("usage credits (pay-as-you-go) ON"), std::string::npos)
        << labelText(app, "claudeOverageLine");
    EXPECT_FALSE(shown(app, "claudeBanner")) << "credits being on is warned about, not a stop";
}

TEST(CodetoolsClaudeGui, AReadOfAShareIsDeniedWithoutAskingAndTheShareIsNeverTouched) {
    ClaudeFolder folder;
    const fs::path touches = folder.project().parent_path() / "touches.txt";
    guitest::App app = launchWithFake(folder, "readShare", { "--record-path-touches", touches.string() });
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"read the share");

    ASSERT_TRUE(conversationShows(app, "denied Read: ")) << conversation(app) << "\n" << output(app);
    const std::string text = conversation(app);
    EXPECT_NE(text.find("127.0.0.1"), std::string::npos) << text;
    EXPECT_NE(text.find("network share"), std::string::npos) << text;
    EXPECT_NE(text.find("Windows sign-in"), std::string::npos) << text;
    EXPECT_FALSE(shown(app, "claudeBanner")) << "a denied path is not a stop";
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }));

    std::ifstream in(touches, std::ios::binary);
    std::stringstream recorded;
    recorded << in.rdbuf();
    const std::string log = recorded.str();
    EXPECT_NE(log.find("inside.cpp"), std::string::npos) << "the recorder must see the local paths it checked:\n" << log;
    EXPECT_EQ(log.find("127.0.0.1"), std::string::npos) << "the share was touched:\n" << log;
}

TEST(CodetoolsClaudeGui, TheLoginTokenNeverShowsInUsageOutputOrTheConversation) {
    ClaudeFolder folder;
    // A fake Claude Code login whose token has expired: the IDE reads it, and must never show or send it.
    const fs::path config = folder.project().parent_path() / "claude-config";
    fs::create_directories(config);
    const std::string token = "sk-ant-oat01-FAKE-TOKEN-for-codetools-guitest";
    std::ofstream(config / ".credentials.json", std::ios::binary)
        << "{\"claudeAiOauth\":{\"accessToken\":\"" << token << "\",\"refreshToken\":\"" << token
        << "-refresh\",\"expiresAt\":1000}}";
    ::SetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", config.wstring().c_str());
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--mcp-pipe",
                                      uniquePipe("token"), "--claude-sidecar", FAKE_SIDECAR_EXE, "--claude-scenario", "normal" });
    ::SetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", nullptr);

    openUsage(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(usageShows(app, "login token has expired")) << usageText(app);
    app.click("claudeUsageRefreshButton");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"hello");
    ASSERT_TRUE(conversationShows(app, "Hello from the fake.")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return output(app).find("turn done") != std::string::npos; }));

    for (const std::string& shownText : { usageText(app), output(app), conversation(app), claudeStatus(app) }) {
        EXPECT_EQ(shownText.find("FAKE-TOKEN"), std::string::npos) << shownText;
    }
}

// LIVE: reads the user's real account usage (read-only, no prompt, no usage spent). Needs a Claude Code login and the
// network, so it is disabled like the other live test.
TEST(CodetoolsClaudeLive, DISABLED_RefreshFromAccountReadsTheRealAccount) {
    ClaudeFolder folder;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--mcp-pipe", uniquePipe("live") });
    openUsage(app);
    ASSERT_FALSE(HasFatalFailure());
    const bool done = waitFor(std::chrono::seconds(30), [&]() {
        const std::string text = usageText(app);
        return text.find("as of ") != std::string::npos || text.find("Last refresh failed") != std::string::npos;
    });
    std::printf("---- Usage ----\n%s\n---- status: %s\n", usageText(app).c_str(), claudeStatus(app).c_str());
    ASSERT_TRUE(done);
    EXPECT_NE(usageText(app).find("Current session (5-hour): "), std::string::npos);
    EXPECT_NE(usageText(app).find("Usage credits (pay-as-you-go): "), std::string::npos);
    EXPECT_EQ(output(app).find("You:"), std::string::npos) << output(app);
}

// LIVE: the real sidecar on the user's Claude Code login. Uses a little of the user's plan usage, so it is disabled:
// run only on purpose, with --gtest_also_run_disabled_tests --gtest_filter=CodetoolsClaudeLive.*
TEST(CodetoolsClaudeLive, DISABLED_ARealPromptStreamsIntoThePanel) {
    ClaudeFolder folder;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--mcp-pipe", uniquePipe("live") });
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"Reply with exactly the words: hello from codetools. Do not use any tools.");
    const bool ended = waitFor(std::chrono::seconds(180), [&]() {
        const std::string text = output(app);
        return text.find("turn done") != std::string::npos || text.find("ERROR") != std::string::npos ||
               shown(app, "claudeBanner") || text.find("stopped unexpectedly") != std::string::npos;
    });
    std::printf("---- Conversation ----\n%s\n---- Output ----\n%s\n---- status: %s\n", conversation(app).c_str(),
                output(app).c_str(), claudeStatus(app).c_str());
    ASSERT_TRUE(ended) << "no end of turn within 3 minutes";
    EXPECT_NE(labelText(app, "claudeAccount").find("Claude Code login (subscription)"), std::string::npos);
    EXPECT_NE(conversation(app).find("hello from codetools"), std::string::npos);
}
