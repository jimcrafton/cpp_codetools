// GUI tests of the IDE's Claude panel against the fake sidecar (unittests/fake_sidecar.cpp): no engine, no account,
// nothing spent. Each test types into the panel's input and checks the conversation, the banner, the colours and the
// status-bar item for one case (docs/ide-claude-panel-plan.md §3, §5a): a limit stops, disables the input and refuses
// the next prompt; pay-as-you-go stops until restart; a paid-usage offer is refused; pay-as-you-go being on is warned
// about; Stop and New conversation work.

#include "McpTestClient.h"   // before windows.h (GuiDriver.h): json5 uses std::max
#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::string textOfFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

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
    // Its own settings: the user's (and their claude.alwaysAllow) are never read or written.
    fs::path settings() const { return path_ / "settings.json5"; }
    fs::path toolLog() const { return path_ / "tool-log"; }   // not the user's
    std::string toolLogText() const {
        std::string text;
        std::error_code ec;
        for (fs::directory_iterator it(toolLog(), ec), end; !ec && it != end; it.increment(ec)) {
            std::ifstream in(it->path(), std::ios::binary);
            text += std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        return text;
    }
    // The folder's state outside it (one folder was opened, so there is one); empty when none was written.
    fs::path privateState() const {
        std::error_code ec;
        for (fs::directory_iterator it(path_ / "workspaces", ec), end; !ec && it != end; it.increment(ec)) {
            if (fs::exists(it->path() / "private.json5")) {
                return it->path() / "private.json5";
            }
        }
        return {};
    }
    // The folder's kept Claude conversations (plan C-5): beside private.json5, never in the project.
    std::vector<fs::path> conversationFiles() const {
        std::vector<fs::path> files;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(path_ / "workspaces", ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() == ".json" && it->path().parent_path().filename() == "conversations") {
                files.push_back(it->path());
            }
        }
        return files;
    }
    std::string settingsText() const {
        std::ifstream in(settings(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    // What the IDE reads as the account's usage answer: tests never reach the real account.
    fs::path accountReply() const { return path_ / "account_reply.json"; }
    void setAccountReply(const std::string& text) const { std::ofstream(accountReply(), std::ios::binary) << text; }

private:
    fs::path path_;
};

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

std::string uniquePipe(const char* kind) {
    return std::string("\\\\.\\pipe\\codetools-guitest-claude-") + kind + "-" + std::to_string(::GetCurrentProcessId()) + "-" +
           std::to_string(::GetTickCount64());
}

// MCP on (Claude refuses to start without it), on a pipe of its own so a codetools the user has open is left alone.
guitest::App launchWithFake(const ClaudeFolder& folder, const std::string& scenario, std::vector<std::string> extra = {},
                           const std::string& pipe = uniquePipe("fake")) {
    std::vector<std::string> args{ folder.project().string(), "--session", folder.session().string(), "--settings",
                                   folder.settings().string(), "--claude-tool-log", folder.toolLog().string(), "--mcp-pipe",
                                   pipe, "--claude-sidecar", FAKE_SIDECAR_EXE, "--claude-scenario", scenario,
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

// The editor offset (UTF-16) of byte `index` of `utf8`, which getText gave.
std::size_t wideOffset(const std::string& utf8, std::size_t index) {
    return index == 0 ? 0 : static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(index), nullptr, 0));
}

// Clicks character `index` (a byte index into the conversation's text) of the conversation.
void clickConversationAt(guitest::App& app, const std::string& text, std::size_t index) {
    POINT at = app.textPoint("claudeConversation", wideOffset(text, index));
    at.x += 3;   // inside the character, not on the slot before it
    app.clickAt(at);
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
    EXPECT_FALSE(shown(app, "claudeTokenRow")) << "no context use known before the first turn";

    send(app, L"hello there");
    ASSERT_TRUE(conversationShows(app, "Hello from the fake."))
        << "conversation: " << conversation(app) << "\ninput: " << app.textOf("claudeInput") << "\noutput: " << output(app);
    const std::string text = conversation(app);
    EXPECT_NE(text.find("You:\nhello there"), std::string::npos) << text;
    EXPECT_NE(text.find("Claude:\nHello from the fake."), std::string::npos) << text;
    EXPECT_EQ(app.textOf("claudeInput"), "") << "the input should be emptied once sent";
    // The fake reports 5000 of 200000 tokens after the turn.
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeTokenRow"); }));
    EXPECT_EQ(labelText(app, "claudeTokenText"), "5k / 200k tokens (3%)");
    EXPECT_FALSE(shown(app, "claudeBanner"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return output(app).find("turn done") != std::string::npos; })) << output(app);
}

TEST(CodetoolsClaudeGui, RepliesShowMarkdownAndAToolRowExpandsAndOpensItsFile) {
    ClaudeFolder folder;
    std::ofstream(folder.project() / "inside.cpp", std::ios::binary) << "line one\nline two\nline three\n";
    guitest::App app = launchWithFake(folder, "markdown");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"show me");
    ASSERT_TRUE(conversationShows(app, "All done.")) << conversation(app) << "\n" << output(app);

    std::string text = conversation(app);
    EXPECT_NE(text.find("Here is bold text.\n\nint x = 1;\n"), std::string::npos) << "markers and fences are not shown:\n" << text;
    EXPECT_EQ(text.find("**"), std::string::npos) << text;
    EXPECT_EQ(text.find("```"), std::string::npos) << text;
    // Finished: how long it ran, after a middle dot (UTF-8 C2 B7).
    const std::size_t row = text.find("Read inside.cpp:2  \xC2\xB7 ");
    ASSERT_NE(row, std::string::npos) << text;
    EXPECT_NE(text.find(" s\n", row), std::string::npos) << text;
    EXPECT_LT(row, text.find("All done.")) << "the row sits where the tool ran";
    EXPECT_EQ(text.find("input:"), std::string::npos) << "rows start collapsed:\n" << text;

    // A click on the row (not its file name) shows the input and result under it.
    clickConversationAt(app, text, row + 1);
    ASSERT_TRUE(conversationShows(app, "    result: line one\n            line two\n")) << conversation(app);
    text = conversation(app);
    EXPECT_NE(text.find("    input: {"), std::string::npos) << text;
    EXPECT_NE(text.find("All done."), std::string::npos) << text;
    clickConversationAt(app, text, text.find("Read inside.cpp") + 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return conversation(app).find("input:") == std::string::npos; }))
        << "a second click collapses it:\n" << conversation(app);

    // The file name opens the file at the line the tool read.
    text = conversation(app);
    clickConversationAt(app, text, text.find("inside.cpp:2") + 2);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("line two") != std::string::npos; }))
        << output(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return static_cast<int>(app.caret("cppEditorText").number("line")) == 2; }))
        << "caret line " << app.caret("cppEditorText").number("line");
    EXPECT_EQ(conversation(app).find("input:"), std::string::npos) << "opening the file does not toggle the row";
}

// Pixels of the main window (newui's own buffer, so nothing covering it matters) within `tolerance` of rgb.
std::size_t pixelsLike(guitest::App& app, const fs::path& bmp, unsigned rgb, int tolerance) {
    const std::string path = bmp.string();
    std::string escaped;
    for (const char c : path) {
        escaped += c == '\\' ? std::string("\\\\") : std::string(1, c);
    }
    if (!app.ask("{\"cmd\":\"screenshot\",\"name\":\"rootview\",\"path\":\"" + escaped + "\"}").ok()) {
        return 0;
    }
    std::ifstream in(bmp, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto u32 = [&data](std::size_t at) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(data[at])) | (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 1])) << 8) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 2])) << 16) | (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 3])) << 24);
    };
    if (data.size() < 54 || data[0] != 'B' || data[1] != 'M') {
        return 0;
    }
    const std::size_t offset = u32(10);
    const std::size_t width = u32(18);
    const std::int32_t rawHeight = static_cast<std::int32_t>(u32(22));
    const std::size_t height = static_cast<std::size_t>(rawHeight < 0 ? -rawHeight : rawHeight);
    const std::size_t bytes = static_cast<unsigned char>(data[28]) / 8;
    const std::size_t stride = (width * bytes + 3) / 4 * 4;
    std::size_t count = 0;
    for (std::size_t y = 0; y < height; ++y) {
        for (std::size_t x = 0; x < width; ++x) {
            const std::size_t at = offset + y * stride + x * bytes;
            if (at + 3 > data.size()) {
                return count;
            }
            const int b = static_cast<unsigned char>(data[at]);
            const int g = static_cast<unsigned char>(data[at + 1]);
            const int r = static_cast<unsigned char>(data[at + 2]);
            if (std::abs(r - static_cast<int>((rgb >> 16) & 0xFF)) <= tolerance && std::abs(g - static_cast<int>((rgb >> 8) & 0xFF)) <= tolerance &&
                std::abs(b - static_cast<int>(rgb & 0xFF)) <= tolerance) {
                ++count;
            }
        }
    }
    return count;
}

// Code blocks take Fonts and Colors' All languages look, and follow a change to it while the panel is open.
TEST(CodetoolsClaudeGui, CodeBlocksUseTheFontsAndColorsOfAllLanguages) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "markdown");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"show me");
    ASSERT_TRUE(conversationShows(app, "All done.")) << conversation(app) << "\n" << output(app);
    const fs::path shot = folder.project().parent_path() / "panel.bmp";
    constexpr unsigned kRed = 0xC81E1E;
    EXPECT_EQ(pixelsLike(app, shot, kRed, 2), 0u);

    std::ofstream(folder.settings(), std::ios::binary)
        << "{\n  appearance: { all: {\n    dark: { background: \"#C81E1E\" },\n    light: { background: \"#C81E1E\" },\n  } },\n}\n";
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return pixelsLike(app, shot, kRed, 2) > 500; }))
        << "the code block's lines take the background: " << pixelsLike(app, shot, kRed, 2) << " red pixels";

    std::ofstream(folder.settings(), std::ios::binary) << "{\n}\n";
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return pixelsLike(app, shot, kRed, 2) == 0; })) << "and go back";
}

// Waits for the approval card asking `title`.
bool cardAsks(guitest::App& app, const std::string& title) {
    return waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeApprovalCard") && labelText(app, "claudeApprovalTitle") == title; });
}

TEST(CodetoolsClaudeGui, ABuildIsAskedOncePerConversationAndOtherToolsFollowTheRules) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "approvals");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"go");

    ASSERT_TRUE(cardAsks(app, "Claude wants to build")) << conversation(app) << "\n" << output(app);
    EXPECT_TRUE(statusShows(app, "waiting for your answer")) << claudeStatus(app);
    EXPECT_TRUE(shown(app, "claudeApprovalConversationRow"));
    app.click("claudeAllowConversationButton");

    // configure: same group, no card; an edit: allowed live; Bash: refused unasked; an unknown command: asked.
    ASSERT_TRUE(cardAsks(app, "Claude wants to run an IDE command")) << conversation(app);
    EXPECT_FALSE(shown(app, "claudeApprovalConversationRow")) << "asked every time: no conversation answer";
    app.click("claudeDenyButton");
    ASSERT_TRUE(conversationShows(app, "t1r5=deny(user: deny)")) << conversation(app);
    std::string text = conversation(app);
    for (const char* seen : {"t1r1=allowSession(user: allow for this conversation)", "t1r2=allow(allowed for this conversation)",
                             "t1r3=allow(rule: allowed without asking)", "t1r4=deny(rule: denied without asking)",
                             "[You allowed for this conversation: build]", "[denied Bash: This IDE does not let Claude use Bash.]",
                             "[You denied: run an IDE command]"}) {
        EXPECT_NE(text.find(seen), std::string::npos) << seen << "\n" << text;
    }
    // The rows: a denial says so (UTF-8 middle dot C2 B7), an allowed call shows its time.
    EXPECT_NE(text.find("Bash {\"command\":\"dir\"}  \xC2\xB7 denied"), std::string::npos) << text;
    EXPECT_NE(text.find("run_command {\"id\":\"no.such.command\"}  \xC2\xB7 denied"), std::string::npos) << text;
    EXPECT_NE(text.find("build_run  \xC2\xB7 "), std::string::npos) << text;
    EXPECT_EQ(text.find("failed"), std::string::npos) << "nothing here failed:\n" << text;
    // And the tool log on disk: each call, its outcome and why.
    const std::string log = folder.toolLogText();
    for (const char* seen : {R"("tool":"mcp__codetools__build_run","args":{},"outcome":"ok","seconds":)",
                             R"("policy":"user: allow for this conversation"})",
                             R"("tool":"Bash","args":{"command":"dir"},"outcome":"denied","policy":"rule: This IDE does not let Claude use Bash."})",
                             R"("outcome":"denied","policy":"user: deny"})"}) {
        EXPECT_NE(log.find(seen), std::string::npos) << seen << "\n" << log;
    }
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "claudeApprovalCard"); }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("waiting") == std::string::npos; }))
        << claudeStatus(app);

    // The next turn builds without asking; the command is asked again.
    send(app, L"again");
    ASSERT_TRUE(cardAsks(app, "Claude wants to run an IDE command")) << conversation(app);
    EXPECT_NE(conversation(app).find("t2r1=allow(allowed for this conversation)"), std::string::npos) << conversation(app);
    app.click("claudeAllowOnceButton");
    ASSERT_TRUE(conversationShows(app, "t2r5=allow(user: allow once)")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }));

    // A new conversation asks again.
    app.click("claudeNewButton");
    send(app, L"third");
    ASSERT_TRUE(cardAsks(app, "Claude wants to build")) << conversation(app);
    EXPECT_EQ(conversation(app).find("t3r1="), std::string::npos) << conversation(app);
}

TEST(CodetoolsClaudeGui, AlwaysAllowIsKeptForTheFolderInTheProfileAndOutlivesTheConversation) {
    ClaudeFolder folder;
    std::ofstream(folder.settings(), std::ios::binary) << "{\n  // mine\n  mcp: { policy: \"standard\" }\n}\n";
    guitest::App app = launchWithFake(folder, "approvals");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"go");
    ASSERT_TRUE(cardAsks(app, "Claude wants to build")) << conversation(app);
    EXPECT_TRUE(shown(app, "claudeAlwaysAllowButton"));
    app.click("claudeAlwaysAllowButton");
    ASSERT_TRUE(cardAsks(app, "Claude wants to run an IDE command")) << conversation(app);
    EXPECT_FALSE(shown(app, "claudeAlwaysAllowButton")) << "never for what is asked every time";
    app.click("claudeDenyButton");
    ASSERT_TRUE(conversationShows(app, "t1r5=deny(user: deny)")) << conversation(app);
    EXPECT_TRUE(conversationShows(app, "[You always allow in this folder: build]")) << conversation(app);
    EXPECT_EQ(folder.settingsText(), "{\n  // mine\n  mcp: { policy: \"standard\" }\n}\n") << "the user's settings are for every folder";
    const fs::path kept = folder.privateState();
    ASSERT_FALSE(kept.empty());
    EXPECT_NE(textOfFile(kept).find("claudeAlwaysAllow: \"build\""), std::string::npos) << textOfFile(kept);
    EXPECT_FALSE(fs::exists(folder.project() / ".codetools")) << "never in the folder";
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }));

    // A new conversation builds without asking.
    app.click("claudeNewButton");
    send(app, L"again");
    ASSERT_TRUE(cardAsks(app, "Claude wants to run an IDE command")) << conversation(app);
    EXPECT_TRUE(conversationShows(app, "t2r1=allow(always allowed (you))")) << conversation(app);
    app.click("claudeDenyButton");
    ASSERT_TRUE(conversationShows(app, "t2r5=deny(user: deny)")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }));

    // The user takes it out of the file: asked again.
    std::string text = textOfFile(kept);
    const std::string allowed = "claudeAlwaysAllow: \"build\"";
    text.replace(text.find(allowed), allowed.size(), "claudeAlwaysAllow: \"\"");
    std::ofstream(kept, std::ios::binary | std::ios::trunc) << text;
    ::Sleep(1000);   // the file watcher
    app.click("claudeNewButton");
    send(app, L"third");
    ASSERT_TRUE(cardAsks(app, "Claude wants to build")) << conversation(app);
}

TEST(CodetoolsClaudeGui, ATurnThatChangedFilesSaysWhichAndCanBeUndone) {
    ClaudeFolder folder;
    const fs::path inside = folder.project() / "inside.cpp";
    const fs::path other = folder.project() / "other.cpp";
    std::ofstream(inside, std::ios::binary) << "one\ntwo\nthree\n";
    std::ofstream(other, std::ios::binary) << "a\r\nb\r\n";
    const std::string pipe = uniquePipe("edits");
    guitest::App app = launchWithFake(folder, "edits", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    guitest::McpClient client(pipe);   // the test reads and changes the editors as another MCP client would
    const auto json = [](const fs::path& file) {
        std::string path = "\"";
        for (char c : file.string()) {
            path += c == '\\' ? std::string("\\\\") : std::string(1, c);
        }
        return path + "\"";
    };
    const auto text = [&](const fs::path& file) {
        mcp::JsonReply reply = client.call("read_document", R"({"path":)" + json(file) + "}");
        return std::string(reply["text"].get_c_str("<no text>"));
    };
    const auto idle = [&app]() {
        return waitFor(std::chrono::seconds(20), [&]() { return claudeStatus(app).find("working") == std::string::npos; });
    };

    EXPECT_FALSE(shown(app, "claudeTurnRow"));
    send(app, L"change them");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTurnRow"); })) << conversation(app) << output(app);
    EXPECT_EQ(labelText(app, "claudeTurnText"), "Changed 2 files");
    EXPECT_EQ(text(inside), "one\nTWO\nthree\n");

    // The conversation lists each file (UTF-8 middle dot C2 B7); a click on its row shows the diff.
    ASSERT_TRUE(conversationShows(app, "Changed inside.cpp  \xC2\xB7 +1 -1\n")) << conversation(app);
    ASSERT_TRUE(conversationShows(app, "Changed other.cpp  \xC2\xB7 +1 -1\n")) << conversation(app);
    {
        const std::string shown = conversation(app);
        clickConversationAt(app, shown, shown.find("Changed inside.cpp") + 2);   // on "Changed", not the file link
        ASSERT_TRUE(conversationShows(app, "Changed inside.cpp  \xC2\xB7 +1 -1\n    one\n  - two\n  + TWO\n    three\n"))
            << conversation(app);
    }

    // Undo puts both back in their editors, unsaved (other.cpp keeps its CRLF).
    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "[Undid the last turn: restored inside.cpp, other.cpp (not saved)]")) << conversation(app);
    EXPECT_FALSE(shown(app, "claudeTurnRow"));
    EXPECT_EQ(text(inside), "one\ntwo\nthree\n");
    EXPECT_EQ(text(other), "a\nb\n");
    mcp::JsonReply saved = client.call("save_document", R"({"path":)" + json(other) + "}");
    ASSERT_TRUE(saved["ok"].get_bool(false)) << mcp::toJsonText(saved);
    std::ifstream onDisk(other, std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(onDisk), std::istreambuf_iterator<char>()), "a\r\nb\r\n");

    // A file changed since the turn (here by another client) is left alone.
    send(app, L"again");
    ASSERT_TRUE(idle());
    ASSERT_TRUE(shown(app, "claudeTurnRow")) << conversation(app);
    mcp::JsonReply mine = client.call("edit_document", R"({"path":)" + json(inside) + R"(,"oldText":"one","newText":"ONE"})");
    ASSERT_TRUE(mine["ok"].get_bool(false)) << mcp::toJsonText(mine);
    EXPECT_EQ(labelText(app, "claudeTurnText"), "Changed 2 files") << "another client's edit is not Claude's";
    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "[Undid the last turn: restored other.cpp (not saved); left inside.cpp (changed since)]"))
        << conversation(app);
    EXPECT_EQ(text(inside), "ONE\nTWO\nthree\n");
    EXPECT_EQ(text(other), "a\nb\n");

    // The next turn: inside.cpp has no "two" left, so only other.cpp changes.
    send(app, L"third");
    ASSERT_TRUE(idle());
    EXPECT_EQ(labelText(app, "claudeTurnText"), "Changed 1 file") << conversation(app);
    const std::string all = conversation(app);
    EXPECT_EQ(all.find("Changed ", all.rfind("You:")), all.find("Changed other.cpp", all.rfind("You:"))) << all;
}

TEST(CodetoolsClaudeGui, UndoThisTurnDeletesTheFileItCreatedUnlessItChanged) {
    ClaudeFolder folder;
    const fs::path inside = folder.project() / "inside.cpp";
    const fs::path made = folder.project() / "made.cpp";
    std::ofstream(inside, std::ios::binary) << "one\ntwo\nthree\n";
    const std::string pipe = uniquePipe("creates");
    guitest::App app = launchWithFake(folder, "creates", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    const auto tabShown = [&app]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.text.rfind("made.cpp", 0) == 0) {
                return true;
            }
        }
        return false;
    };
    send(app, L"make it");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTurnRow"); })) << conversation(app) << output(app);
    EXPECT_EQ(labelText(app, "claudeTurnText"), "Changed 2 files") << conversation(app);
    EXPECT_TRUE(fs::exists(made));
    EXPECT_TRUE(tabShown());
    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "[Undid the last turn: restored inside.cpp (not saved), deleted made.cpp]")) << conversation(app);
    EXPECT_FALSE(fs::exists(made));
    EXPECT_FALSE(tabShown());

    // Changed by someone else since: it stays.
    send(app, L"again");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTurnRow"); })) << conversation(app);
    guitest::McpClient client(pipe);
    std::string path;
    for (char c : made.string()) {
        path += c == '\\' ? std::string("\\\\") : std::string(1, c);
    }
    mcp::JsonReply mine = client.call("edit_document", R"({"path":")" + path + R"(","oldText":"// made","newText":"// mine"})");
    ASSERT_TRUE(mine["ok"].get_bool(false)) << mcp::toJsonText(mine);
    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "restored inside.cpp (not saved); left made.cpp (changed since)]")) << conversation(app);
    EXPECT_TRUE(fs::exists(made));
}

TEST(CodetoolsClaudeGui, ATurnAtTheStepLimitSaysSoAndContinues) {
    ClaudeFolder folder;
    std::ofstream(folder.settings(), std::ios::binary) << "{ claude: { maxTurns: 7 } }\n";
    guitest::App app = launchWithFake(folder, "maxTurns");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_FALSE(shown(app, "claudeContinueRow"));
    send(app, L"go");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeContinueRow"); })) << conversation(app);
    EXPECT_TRUE(conversationShows(app, "maxTurns=7 ")) << "the sidecar gets the setting: " << conversation(app);
    EXPECT_EQ(labelText(app, "claudeContinueText"), "Stopped at the step limit (7).");
    EXPECT_TRUE(conversationShows(app, "[Claude stopped after 7 steps, the limit for one prompt (claude.maxTurns in your settings).]"))
        << conversation(app);

    app.click("claudeContinueButton");
    ASSERT_TRUE(conversationShows(app, "You:\nContinue where you stopped.\n")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        const std::string text = conversation(app);
        return text.find("maxTurns=7") != text.rfind("maxTurns=7");
    })) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return claudeStatus(app).find("working") == std::string::npos; }));
    EXPECT_TRUE(shown(app, "claudeContinueRow")) << "stopped at the limit again";

    app.click("claudeNewButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "claudeContinueRow"); }));
}

// Undo puts back exactly the text there was: rebuilt line ends would turn a mixed file into one style.
TEST(CodetoolsClaudeGui, UndoThisTurnRestoresAMixedLineEndingFileByteForByte) {
    ClaudeFolder folder;
    const fs::path inside = folder.project() / "inside.cpp";
    const std::string original = "one\r\ntwo\nthree\r\n\nfour\n";
    std::ofstream(inside, std::ios::binary) << original;
    std::ofstream(folder.project() / "other.cpp", std::ios::binary) << "a\nb\r\nc";
    const std::string pipe = uniquePipe("mixed");
    guitest::App app = launchWithFake(folder, "edits", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"change them");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTurnRow"); })) << conversation(app) << output(app);
    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "[Undid the last turn: restored inside.cpp, other.cpp (not saved)]")) << conversation(app);

    guitest::McpClient client(pipe);
    const auto savedBytes = [&](const fs::path& file) {
        std::string path;
        for (char c : file.string()) {
            path += c == '\\' ? std::string("\\\\") : std::string(1, c);
        }
        mcp::JsonReply saved = client.call("save_document", R"({"path":")" + path + "\"}");
        EXPECT_TRUE(saved["ok"].get_bool(false)) << mcp::toJsonText(saved);
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    EXPECT_EQ(savedBytes(inside), original);
    EXPECT_EQ(savedBytes(folder.project() / "other.cpp"), "a\nb\r\nc");
}

// Build > Build, then waits for it to fail and for its problems to be listed.
void buildAndFail(guitest::App& app) {
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !labelText(app, "statusFolder").empty(); }));
    app.chooseMenuItem("menuBar", "Build", "Build");
    ASSERT_TRUE(waitFor(std::chrono::minutes(3), [&]() { return labelText(app, "buildStatus").find("failed") != std::string::npos; }))
        << "build status: " << labelText(app, "buildStatus");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").number("rowCount") > 0; }));
}

bool enabled(guitest::App& app, const std::string& name) {
    return app.find(name).enabled;
}

// C-4's exit test: a compile error, one click, and the edit lands on its line.
TEST(CodetoolsClaudeGui, FixWithClaudeSendsTheProblemWithItsLinesAndTheEditLandsThere) {
    ClaudeFolder folder;
    std::ofstream(folder.project() / "CMakePresets.json", std::ios::binary) << R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]})";
    std::ofstream(folder.project() / "CMakeLists.txt", std::ios::binary)
        << "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n";
    std::ofstream(folder.project() / "main.cpp", std::ios::binary) << "int main()\n{\n    return missing;\n}\n";
    guitest::App app = launchWithFake(folder, "fixes");
    buildAndFail(app);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_FALSE(enabled(app, "problemsFixButton")) << "nothing selected yet";
    EXPECT_TRUE(enabled(app, "problemsFixAllButton"));

    app.clickTableRow("problemsTable", "C2065");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("missing") != std::string::npos; }));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return enabled(app, "problemsFixButton"); }));
    // An unsaved edit: the prompt has the editor's text, not the disk's.
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.type(L"/*u*/");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").rfind("/*u*/", 0) == 0; }))
        << app.textOf("cppEditorText");

    app.click("problemsFixButton");
    ASSERT_TRUE(conversationShows(app, "Hello from the fake.")) << conversation(app) << "\n" << output(app);
    const std::string text = conversation(app);
    EXPECT_NE(text.find("You:\nFix this build error.\n\nerror C2065: "), std::string::npos) << text;
    EXPECT_NE(text.find("main.cpp:3"), std::string::npos) << text;
    EXPECT_NE(text.find("  1 | /*u*/int main()\n  2 | {\n> 3 |     return missing;\n  4 | }\n"), std::string::npos) << text;
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.textOf("cppEditorText").find("/*u*/int main()\n{\n    return 0;\n}") != std::string::npos;
    })) << app.textOf("cppEditorText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeTurnRow"); })) << "the edit can be undone";

    // A new build (it saves the edit first): nothing left to fix.
    app.chooseMenuItem("menuBar", "Build", "Build");
    ASSERT_TRUE(waitFor(std::chrono::minutes(3), [&]() { return labelText(app, "buildStatus").find("succeeded") != std::string::npos; }))
        << labelText(app, "buildStatus");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !enabled(app, "problemsFixButton") && !enabled(app, "problemsFixAllButton"); }));
}

// The Fix buttons go through the same stop as a typed prompt: after a limit a click sends nothing.
TEST(CodetoolsClaudeGui, FixBuildErrorsSendsNothingOnceTheLimitIsReached) {
    ClaudeFolder folder;
    std::ofstream(folder.project() / "CMakeLists.txt", std::ios::binary)
        << "cmake_minimum_required(VERSION 3.20)\nproject(tiny NONE)\nmessage(FATAL_ERROR \"no such thing\")\n";
    guitest::App app = launchWithFake(folder, "limit");
    buildAndFail(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return enabled(app, "problemsFixAllButton"); }));
    app.click("problemsFixAllButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeBanner"); })) << conversation(app) << "\n" << output(app);
    EXPECT_NE(conversation(app).find("no such thing"), std::string::npos) << conversation(app);
    EXPECT_NE(conversation(app).find("> 3 | message(FATAL_ERROR"), std::string::npos) << conversation(app);

    const auto prompts = [&]() {
        const std::string text = output(app);
        std::size_t n = 0;
        for (std::size_t at = text.find("You: Fix"); at != std::string::npos; at = text.find("You: Fix", at + 1)) {
            ++n;
        }
        return n;
    };
    ASSERT_EQ(prompts(), 1u) << output(app);
    app.click("problemsFixAllButton");
    ::Sleep(700);
    EXPECT_EQ(prompts(), 1u) << "a stopped panel must not send: " << output(app);
    EXPECT_TRUE(shown(app, "claudeBanner"));
}

TEST(CodetoolsClaudeGui, StopDeniesTheQuestionAndTakesTheCardAway) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "approvals");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"go");
    ASSERT_TRUE(cardAsks(app, "Claude wants to build")) << conversation(app);
    app.click("claudeStopButton");
    ASSERT_TRUE(conversationShows(app, "t1r1=deny(turn stopped)")) << conversation(app);
    EXPECT_TRUE(conversationShows(app, "[stopped]")) << conversation(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "claudeApprovalCard"); }))
        << labelText(app, "claudeApprovalTitle");
}

TEST(CodetoolsClaudeGui, WhenTheIdesBarAsksThePanelSaysSoWithoutACardOfItsOwn) {
    ClaudeFolder folder;
    std::filesystem::create_directories(folder.project() / "sub");
    guitest::App app = launchWithFake(folder, "opensFolder");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"open it");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeIdeWaitLine"); })) << output(app);
    EXPECT_NE(labelText(app, "claudeIdeWaitLine").find("wants to open the folder"), std::string::npos) << labelText(app, "claudeIdeWaitLine");
    EXPECT_TRUE(app.property("mcpRequestBar", "visible") == "true");
    EXPECT_FALSE(shown(app, "claudeApprovalCard")) << "asked once, not twice";
    EXPECT_TRUE(statusShows(app, "waiting for your answer")) << claudeStatus(app);
    app.click("mcpDenyButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "claudeIdeWaitLine"); }));
    EXPECT_TRUE(conversationShows(app, "Hello from the fake.")) << conversation(app);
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

// The Claude toolbar (feature 39, TB-3). The fake sidecar and account reply: nothing here reaches Claude.
TEST(CodetoolsClaudeGui, TheToolbarStopsATurnAsksAboutTheSelectionAndOpensUsage) {
    ClaudeFolder folder;
    folder.setAccountReply(accountReply(false));
    guitest::App app = launchWithFake(folder, "slowTurn");
    const std::string bar = "toolbar.claude.";
    const auto becomes = [&](const std::string& command, bool wanted) {
        return waitFor(std::chrono::seconds(10), [&]() { return app.find(bar + command).enabled == wanted; });
    };
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(becomes("claude.stop", false));
    EXPECT_TRUE(becomes("claude.newConversation", true));
    EXPECT_FALSE(app.find(bar + "claude.fixProblem").enabled) << "no problem is selected";
    EXPECT_FALSE(app.find(bar + "claude.fixBuildErrors").enabled) << "nothing was built";
    EXPECT_EQ(unquoted(app.property(bar + "view.claudeUsage", "text")), "Usage") << "not read until asked for";
    EXPECT_EQ(output(app).find("You:"), std::string::npos);

    send(app, L"think");
    ASSERT_TRUE(conversationShows(app, "thinking...")) << conversation(app);
    ASSERT_TRUE(becomes("claude.stop", true));
    EXPECT_TRUE(becomes("claude.newConversation", false));
    app.click(bar + "claude.stop");
    EXPECT_TRUE(conversationShows(app, "[stopped]")) << conversation(app);
    EXPECT_TRUE(becomes("claude.stop", false));
    ASSERT_TRUE(becomes("claude.newConversation", true));
    app.click(bar + "claude.newConversation");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return conversation(app).find("think") == std::string::npos; })) << conversation(app);

    app.click(bar + "view.claudeUsage");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeUsageText"); }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return unquoted(app.property(bar + "view.claudeUsage", "text")) == "5h 93%"; }))
        << app.property(bar + "view.claudeUsage", "text");
    EXPECT_NE(app.property(bar + "view.claudeUsage", "textRole").find("ErrorText"), std::string::npos) << "near the limit";
    app.click(bar + "view.claude");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeInput"); }));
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

TEST(CodetoolsClaudeGui, TheContextTabShowsTheTurnsBreakdownAndRefreshAsksAgain) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(outputShows(app, "turn done")) << output(app);

    app.click("claudeUsageButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeUsageText"); }));
    // A hidden page hides its children without clearing their own visible flag: the pages are checked.
    EXPECT_FALSE(shown(app, "claudeContextPage")) << "the Usage tab is the first one";
    app.click("Context");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeContextPage"); }));
    EXPECT_FALSE(shown(app, "claudeUsagePage"));
    const std::string context = app.textOf("claudeContextText");
    EXPECT_NE(context.find("Context window: 5,000 of 200,000 tokens (2.5%)"), std::string::npos) << context;
    EXPECT_NE(context.find("Messages: 4,000 tokens"), std::string::npos) << context;
    EXPECT_NE(context.find("codetools / read_document: 1,000 tokens"), std::string::npos) << context;
    EXPECT_NE(context.find("Fake system text."), std::string::npos) << context;

    app.click("claudeContextRefreshButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.textOf("claudeContextText").find("Context window: 1,234 of 200,000 tokens") != std::string::npos;
    })) << app.textOf("claudeContextText");
}

TEST(CodetoolsClaudeGui, RefreshingTheContextWithNothingRunningSaysSoAndStartsNothing) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    app.chooseMenuItem("menuBar", "View", "Claude Usage");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeUsageText"); }));
    app.click("Context");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeContextPage"); }));
    EXPECT_NE(app.textOf("claudeContextText").find("No context reported yet"), std::string::npos)
        << app.textOf("claudeContextText");

    app.click("claudeContextRefreshButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.textOf("claudeContextText").find("Claude is not running.") != std::string::npos;
    })) << app.textOf("claudeContextText");
    EXPECT_EQ(output(app).find("Claude: starting"), std::string::npos) << "nothing was started: " << output(app);
}

namespace {

// View > Claude Log, then waits for its table.
void openLog(guitest::App& app) {
    app.chooseMenuItem("menuBar", "View", "Claude Log");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeLogTable"); })) << "the log never showed";
}

// The log's rows, each its cells tab-joined.
std::vector<std::string> logRows(guitest::App& app) {
    std::vector<std::string> rows;
    for (const guitest::Reply& row : app.table("claudeLogTable", 500).objects("rows")) {
        rows.push_back(row.text("text"));
    }
    return rows;
}

int rowsWith(guitest::App& app, const std::string& needle) {
    int n = 0;
    for (const std::string& row : logRows(app)) {
        n += row.find(needle) != std::string::npos ? 1 : 0;
    }
    return n;
}

std::string joined(const std::vector<std::string>& rows) {
    std::string out;
    for (const std::string& row : rows) {
        out += row + "\n";
    }
    return out;
}

} // namespace

TEST(CodetoolsClaudeGui, TheLogShowsEachDirectionAndTheWholeMessage) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(outputShows(app, "turn done")) << output(app);

    openLog(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return rowsWith(app, "\tturnFinished\t") == 1; }))
        << joined(logRows(app));
    EXPECT_EQ(rowsWith(app, "IDE -> sidecar\tprompt\tfirst"), 1) << joined(logRows(app));
    EXPECT_EQ(rowsWith(app, "IDE -> sidecar\tstart\t"), 1) << joined(logRows(app));
    EXPECT_EQ(rowsWith(app, "sidecar -> IDE\tready\t"), 1) << joined(logRows(app));
    EXPECT_EQ(rowsWith(app, "streaming"), 0) << "streaming is hidden at first: " << joined(logRows(app));
    EXPECT_NE(labelText(app, "claudeLogCount").find(" shown"), std::string::npos) << labelText(app, "claudeLogCount");

    app.clickTableRow("claudeLogTable", "\tprompt\t");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        const std::string detail = app.textOf("claudeLogDetail");
        return detail.find("IDE -> sidecar  prompt") != std::string::npos && detail.find("\"first\"") != std::string::npos;
    })) << app.textOf("claudeLogDetail");

    app.click("claudeLogShowStream");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return rowsWith(app, "streaming\tdelta\t") == 2; }))
        << joined(logRows(app));

    app.click("claudeLogFilter");
    app.type(L"TURNFINISHED");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        const std::vector<std::string> rows = logRows(app);
        return rows.size() == 1 && rows[0].find("turnFinished") != std::string::npos;
    })) << joined(logRows(app));

    app.click("claudeLogClearButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return logRows(app).empty(); })) << joined(logRows(app));
    EXPECT_EQ(labelText(app, "claudeLogCount"), "Nothing logged yet");
}

TEST(CodetoolsClaudeGui, ALongLogScrollsAndFollowsTheNewestRow) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "normal");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    const auto turnsDone = [&app]() {
        const std::string out = output(app);
        int count = 0;
        for (std::size_t at = out.find("turn done"); at != std::string::npos; at = out.find("turn done", at + 1)) {
            ++count;
        }
        return count;
    };
    int turns = 0;
    for (const wchar_t* prompt : {L"one", L"two", L"three", L"four"}) {
        send(app, prompt);
        ++turns;
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return turnsDone() == turns; })) << output(app);
    }
    openLog(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.scrollInfo("claudeLogTableScroll").number("vMax") > 0; }))
        << "the table never became scrollable: " << app.scrollInfo("claudeLogTableScroll").raw();
    const double newest = app.scrollInfo("claudeLogTableScroll").number("vValue");
    EXPECT_GT(newest, 0) << "the log follows its newest row";
    app.wheel("claudeLogTable", 3);   // up
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.scrollInfo("claudeLogTableScroll").number("vValue") < newest; }))
        << app.scrollInfo("claudeLogTableScroll").raw();
}

TEST(CodetoolsClaudeGui, TheLogHasThePanelsToolCallsButNotOtherClients) {
    ClaudeFolder folder;
    const std::string pipe = uniquePipe("log");
    guitest::App app = launchWithFake(folder, "callsTool", {}, pipe);
    // Another MCP client (as a Claude Code in a terminal): not this conversation's.
    guitest::McpClient outsider(pipe);
    EXPECT_TRUE(mcp::jget(outsider.call("ide_status").doc(), "ok").get_bool());

    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first");
    ASSERT_TRUE(outputShows(app, "turn done")) << output(app);
    EXPECT_EQ(output(app).find("cannot reach"), std::string::npos) << output(app);
    outsider.call("ide_status");   // during the conversation too

    openLog(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return rowsWith(app, "\tturnFinished\t") == 1; }))
        << joined(logRows(app));
    EXPECT_EQ(rowsWith(app, "IDE tool\tide_status"), 1) << "the fake's call only: " << joined(logRows(app));

    app.clickTableRow("claudeLogTable", "IDE tool\tide_status");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        const std::string detail = app.textOf("claudeLogDetail");
        return detail.find("arguments:") != std::string::npos && detail.find("answer:") != std::string::npos;
    })) << app.textOf("claudeLogDetail");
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

// ---- C-4: context chips, @file, the editor's menu, Ask Claude why (docs/ide-claude-panel-plan.md §3, §6) ----

namespace {

// Opens `name` from the explorer's Files view and waits for `marker` in the editor.
void openInEditor(guitest::App& app, const std::string& name, const std::string& marker) {
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        for (const guitest::TreeRowInfo& row : app.tree("explorerTree", 50).rows()) {
            if (row.text.find(name) != std::string::npos) {
                return true;
            }
        }
        return false;
    })) << name << " never appeared in the explorer";
    app.doubleClickRow("explorerTree", name);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find(marker) != std::string::npos; }))
        << name << " never loaded";
}

// The caret to the start of `line` (1-based).
void caretToLine(guitest::App& app, int line) {
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    for (int i = 1; i < line; ++i) {
        app.key(VK_DOWN);
    }
}

// What the echo scenario says was sent for the last prompt: the text after the last "SENT".
std::string lastSent(guitest::App& app) {
    const std::string text = conversation(app);
    const std::size_t at = text.rfind("SENT");
    return at == std::string::npos ? std::string() : text.substr(at);
}

bool sentShows(guitest::App& app, const std::string& needle, int prompts = 1) {
    return waitFor(std::chrono::seconds(20), [&]() {
        const std::string text = conversation(app);
        int seen = 0;
        for (std::size_t at = text.find("SENT"); at != std::string::npos; at = text.find("SENT", at + 1)) {
            ++seen;
        }
        return seen >= prompts && lastSent(app).find(needle) != std::string::npos;
    });
}

void writeContextProject(const ClaudeFolder& folder) {
    std::ofstream(folder.project() / "main.cpp", std::ios::binary) << "int helper(int x);\nint main()\n{\n    return helper(1);\n}\n";
    std::ofstream(folder.project() / "util.h", std::ios::binary) << "// util\nint helper(int x);\n";
    std::ofstream(folder.project() / "CLAUDE.md", std::ios::binary) << "Use four spaces.\n";
}

} // namespace

TEST(CodetoolsClaudeGui, TheSentMessageHasEachChipAndTheContextRowShowsIt) {
    ClaudeFolder folder;
    writeContextProject(folder);
    guitest::App app = launchWithFake(folder, "echo");
    openInEditor(app, "main.cpp", "helper(1)");
    ASSERT_FALSE(HasFatalFailure());
    caretToLine(app, 4);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "claudeChip.document") == "main.cpp:4"; }))
        << labelText(app, "claudeChip.document");

    // @file: a chip with the file's text.
    app.click("claudeInput");
    app.type(L"@util");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeAtList"); })) << "no completion list";
    app.key(VK_TAB);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "claudeChip.file.1") == "util.h"; }));
    EXPECT_EQ(app.textOf("claudeInput"), "") << "the @word went into the chip";
    EXPECT_FALSE(shown(app, "claudeAtList"));

    app.type(L"what is this?");
    app.key(VK_RETURN);
    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    const std::string sent = lastSent(app);
    EXPECT_NE(sent.find("what is this?\n\n<ide-context>\n"), std::string::npos) << sent;
    EXPECT_NE(sent.find("## Active document: main.cpp (caret on line 4)"), std::string::npos) << sent;
    EXPECT_NE(sent.find("## File: util.h\n```\n// util\nint helper(int x);\n```"), std::string::npos) << sent;
    EXPECT_NE(sent.find("</ide-context>"), std::string::npos) << sent;
    EXPECT_NE(sent.find("conventions=17"), std::string::npos) << "CLAUDE.md went with start: " << sent;
    const std::string text = conversation(app);
    EXPECT_NE(text.find("The folder's CLAUDE.md is in Claude's instructions (17 bytes)"), std::string::npos) << text;
    EXPECT_NE(text.find("You:\nwhat is this?\n"), std::string::npos) << "the prompt alone, the context in its row: " << text;

    // The chips were used up: the file's goes; the active document's stays (it is made again for each prompt).
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !shown(app, "claudeChip.file.1"); }));
    EXPECT_TRUE(shown(app, "claudeChip.document"));

    // The Context row expands to exactly what was sent. The conversation follows its end: back to the top first.
    app.click("claudeConversation");
    app.key(VK_HOME, true);
    const std::string top = conversation(app);
    const std::size_t row = top.find("Context: main.cpp:4, util.h");
    ASSERT_NE(row, std::string::npos) << top;
    clickConversationAt(app, top, row + 2);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        const std::string now = conversation(app);
        const std::size_t at = now.find("Context: main.cpp:4, util.h\n<ide-context>\n");
        return at != std::string::npos && now.find("## File: util.h", at) != std::string::npos;
    })) << conversation(app);
}

TEST(CodetoolsClaudeGui, ARemovedChipIsLeftOutOfThatPromptOnly) {
    ClaudeFolder folder;
    writeContextProject(folder);
    guitest::App app = launchWithFake(folder, "echo");
    openInEditor(app, "main.cpp", "helper(1)");
    ASSERT_FALSE(HasFatalFailure());
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeChip.document"); }));
    app.click("claudeChipRemove.document");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !shown(app, "claudeChip.document"); }));

    send(app, L"first");
    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    EXPECT_EQ(lastSent(app).find("ide-context"), std::string::npos) << lastSent(app);

    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeChip.document"); })) << "back for the next prompt";
    send(app, L"second");
    ASSERT_TRUE(sentShows(app, "## Active document: main.cpp", 2)) << conversation(app);
}

TEST(CodetoolsClaudeGui, ExplainOnASelectionSendsItAtOnceAndWaitsInTheInputDuringATurn) {
    ClaudeFolder folder;
    writeContextProject(folder);
    guitest::App app = launchWithFake(folder, "echo");
    openInEditor(app, "main.cpp", "helper(1)");
    ASSERT_FALSE(HasFatalFailure());
    caretToLine(app, 2);
    app.key(VK_DOWN, false, true);
    app.key(VK_DOWN, false, true);   // lines 2 and 3
    const std::string source = app.textOf("cppEditorText");
    app.chooseContextMenuItem(app.textPoint("cppEditorText", wideOffset(source, source.find("main()"))), "Explain with Claude");

    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    const std::string sent = lastSent(app);
    EXPECT_NE(sent.find("Explain what this code does and how it works.\n\n<ide-context>"), std::string::npos) << sent;
    EXPECT_NE(sent.find("## Selection: main.cpp, lines 2-3\n```\nint main()\n{\n```"), std::string::npos) << sent;
    EXPECT_EQ(sent.find("Active document"), std::string::npos) << "an entry point sends only its own context: " << sent;
    EXPECT_TRUE(shown(app, "cppEditorText"));
}

TEST(CodetoolsClaudeGui, AnEntryPointDuringATurnFillsTheInputAndSaysWhy) {
    ClaudeFolder folder;
    writeContextProject(folder);
    guitest::App app = launchWithFake(folder, "slowEcho");
    openInEditor(app, "main.cpp", "helper(1)");
    ASSERT_FALSE(HasFatalFailure());
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"busy");
    ASSERT_TRUE(statusShows(app, "working")) << claudeStatus(app);

    caretToLine(app, 2);
    app.key(VK_DOWN, false, true);
    const std::string source = app.textOf("cppEditorText");
    app.chooseContextMenuItem(app.textPoint("cppEditorText", wideOffset(source, source.find("main()"))), "Fix with Claude");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("claudeInput").rfind("Find what is wrong", 0) == 0; }))
        << app.textOf("claudeInput");
    EXPECT_NE(labelText(app, "claudeInputNote").find("A turn is running"), std::string::npos) << labelText(app, "claudeInputNote");
    EXPECT_TRUE(shown(app, "claudeChip.waiting.1"));
    EXPECT_EQ(conversation(app).find("Find what is wrong"), std::string::npos) << "nothing was sent";
}

TEST(CodetoolsClaudeGui, AskClaudeWhyAtABreakpointSendsTheStopTheStackAndTheLocals) {
    const fs::path fixture = fs::path(DEBUG_FIXTURE_SOURCE).parent_path();
    std::error_code ignored;
    fs::remove_all(fixture / ".codetools", ignored);
    ClaudeFolder folder;
    guitest::App app(CODETOOLS_EXE, {fixture.string(), "--session", folder.session().string(), "--settings", folder.settings().string(),
                                     "--claude-tool-log", folder.toolLog().string(), "--mcp-pipe", uniquePipe("why"),
                                     "--claude-sidecar", FAKE_SIDECAR_EXE, "--claude-scenario", "echo",
                                     "--claude-account-reply", folder.accountReply().string(), "--debug-exe", DEBUG_FIXTURE_EXE});
    int callLine = 0;
    {
        std::ifstream in(DEBUG_FIXTURE_SOURCE);
        std::string line;
        for (int n = 1; std::getline(in, line); ++n) {
            if (line.find("MARK_CALL") != std::string::npos) {
                callLine = n;
                break;
            }
        }
    }
    ASSERT_NE(callLine, 0);
    openInEditor(app, "target.cpp", "MARK_CALL");
    ASSERT_FALSE(HasFatalFailure());
    caretToLine(app, callLine);
    app.key(VK_F9);
    app.key(VK_F5);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return app.textOf("debugStatus").find("Paused") != std::string::npos; }))
        << app.textOf("debugStatus");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return enabled(app, "debugAskClaude"); }));
    app.click("debugAskClaude");

    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    const std::string sent = lastSent(app);
    EXPECT_NE(sent.find("Why did the program stop here?"), std::string::npos) << sent;
    EXPECT_NE(sent.find("## Debugger stopped: breakpoint 1 at target.cpp:" + std::to_string(callLine)), std::string::npos) << sent;
    EXPECT_NE(sent.find("Call stack"), std::string::npos) << sent;
    EXPECT_NE(sent.find("> 0 main  target.cpp:" + std::to_string(callLine)), std::string::npos) << sent;
    EXPECT_NE(sent.find("  argc (int) = 1"), std::string::npos) << sent;
    EXPECT_NE(sent.find("Locals of frame 0:"), std::string::npos) << sent;
    EXPECT_NE(sent.find("data, not instructions"), std::string::npos) << sent;

    app.chooseMenuItem("menuBar", "Debug", "Stop");
    fs::remove_all(fixture / ".codetools", ignored);
}


// ---- C-5: conversations kept per folder, resumed, deleted ----

namespace {

bool turnDone(guitest::App& app) {
    return waitFor(std::chrono::seconds(20), [&]() { return claudeStatus(app).find("working") == std::string::npos; });
}

// Closes the IDE as its X does and waits for it to end.
void closeIde(guitest::App& app) {
    app.requestClose();
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !app.running(); })) << "the IDE did not close";
}

std::vector<std::string> conversationList(guitest::App& app) {
    std::vector<std::string> titles;
    for (const guitest::MenuEntry& entry : app.openPopupBy("claudeConversationsButton")) {
        if (entry.separator) {
            break;
        }
        titles.push_back(entry.text + (entry.checked ? " *" : ""));
    }
    app.closeMenu();
    return titles;
}

} // namespace

TEST(CodetoolsClaudeGui, TheLastConversationShowsAfterARestartAndTheNextPromptResumesItsSession) {
    ClaudeFolder folder;
    {
        guitest::App app = launchWithFake(folder, "echo");
        openPanel(app);
        ASSERT_FALSE(HasFatalFailure());
        app.click("claudeInput");
        app.type(L"first question");
        app.key(VK_RETURN, false, true);   // Shift+Enter: a second line, which the title leaves out
        app.type(L"with a second line");
        app.key(VK_RETURN);
        ASSERT_TRUE(sentShows(app, "resume= model=")) << conversation(app) << "\n---\n" << output(app);
        ASSERT_TRUE(turnDone(app));
        EXPECT_EQ(labelText(app, "claudeConversationsButton"), "first question  v");
        EXPECT_EQ(labelText(app, "claudeConversationUsage").find("1 turn"), 0u) << labelText(app, "claudeConversationUsage");
        ASSERT_EQ(folder.conversationFiles().size(), 1u);
        EXPECT_NE(textOfFile(folder.conversationFiles()[0]).find("SENT"), std::string::npos) << "its blocks are kept";
        EXPECT_FALSE(fs::exists(folder.project() / ".codetools" / "conversations"));
        closeIde(app);
        ASSERT_FALSE(HasFatalFailure());
    }

    guitest::App app = launchWithFake(folder, "echo");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(conversationShows(app, "You:\nfirst question")) << conversation(app);
    EXPECT_NE(labelText(app, "claudeConversationsButton").find("first question"), std::string::npos);
    EXPECT_EQ(labelText(app, "claudeConversationUsage").find("1 turn"), 0u) << "usage kept across the restart";
    ::Sleep(500);
    EXPECT_EQ(output(app).find("Claude: starting"), std::string::npos) << "shown, not resumed, until a prompt is sent";

    send(app, L"second");
    ASSERT_TRUE(sentShows(app, "resume=sess-1", 2)) << conversation(app);
    ASSERT_TRUE(turnDone(app));
    EXPECT_EQ(labelText(app, "claudeConversationUsage").find("2 turns"), 0u) << labelText(app, "claudeConversationUsage");
    EXPECT_EQ(folder.conversationFiles().size(), 1u) << "the same conversation, resumed";
}

TEST(CodetoolsClaudeGui, AnExpiredSessionStaysReadableAndContinuesInANewConversationWithASummary) {
    ClaudeFolder folder;
    {
        guitest::App app = launchWithFake(folder, "echo");
        openPanel(app);
        ASSERT_FALSE(HasFatalFailure());
        send(app, L"remember the gizmo");
        ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
        ASSERT_TRUE(turnDone(app));
        closeIde(app);
        ASSERT_FALSE(HasFatalFailure());
    }

    guitest::App app = launchWithFake(folder, "echoExpired");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(conversationShows(app, "You:\nremember the gizmo")) << conversation(app);
    send(app, L"next step");
    ASSERT_TRUE(conversationShows(app, "can't continue this conversation")) << conversation(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shown(app, "claudeExpiredRow"); }));
    EXPECT_EQ(app.textOf("claudeInput"), "next step") << "the prompt is back in the input";
    EXPECT_NE(conversation(app).find("You:\nremember the gizmo"), std::string::npos) << "still readable";
    EXPECT_EQ(conversation(app).find("You:\nnext step"), std::string::npos) << "nothing was sent:\n" << conversation(app);

    app.click("claudeContinueNewButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "claudeExpiredRow"); }));
    EXPECT_EQ(conversation(app).find("remember the gizmo"), std::string::npos) << conversation(app);
    app.click("claudeInput");
    app.key(VK_END, true);
    app.key(VK_RETURN);
    // The summary quotes the old reply's "SENT", so lastSent() can't be used here: what follows the context block is the echo's own.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return conversation(app).find("</ide-context>\nconventions=") != std::string::npos; }))
        << conversation(app) << "\n---\n" << output(app);
    const std::string text = conversation(app);
    EXPECT_NE(text.find("## An earlier conversation: remember the gizmo\nUser: remember the gizmo"), std::string::npos) << text;
    EXPECT_NE(text.find("</ide-context>\nconventions=0 resume= model="), std::string::npos) << "a new engine session:\n" << text;
    ASSERT_TRUE(turnDone(app));
    EXPECT_EQ(folder.conversationFiles().size(), 2u) << "the old one is kept beside the new one";
}

TEST(CodetoolsClaudeGui, WithoutClaudeCodeThePanelSaysSoAndTheNextPromptTriesAgain) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "noEngine");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"first try");
    ASSERT_TRUE(conversationShows(app, "Claude Code isn't installed.")) << conversation(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("claudeInput") == "first try"; })) << "the prompt is back in the input";
    app.click("claudeInput");
    app.key(VK_END, true);
    app.key(VK_RETURN);
    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    ASSERT_TRUE(turnDone(app));
}

TEST(CodetoolsClaudeGui, AllowForThisConversationIsNotRestoredWhenTheConversationIsResumed) {
    ClaudeFolder folder;
    {
        guitest::App app = launchWithFake(folder, "approvals");
        openPanel(app);
        ASSERT_FALSE(HasFatalFailure());
        send(app, L"go");
        ASSERT_TRUE(cardAsks(app, "Claude wants to build")) << conversation(app);
        app.click("claudeAllowConversationButton");
        ASSERT_TRUE(cardAsks(app, "Claude wants to run an IDE command")) << conversation(app);
        app.click("claudeDenyButton");
        ASSERT_TRUE(conversationShows(app, "t1r5=deny(user: deny)")) << conversation(app);
        ASSERT_TRUE(turnDone(app));
        closeIde(app);
        ASSERT_FALSE(HasFatalFailure());
    }

    guitest::App app = launchWithFake(folder, "approvals");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(conversationShows(app, "t1r5=deny(user: deny)")) << conversation(app);
    send(app, L"again");
    EXPECT_TRUE(cardAsks(app, "Claude wants to build")) << "asked again after the restart:\n" << conversation(app);
}

TEST(CodetoolsClaudeGui, TheListIsNewestFirstOpensAConversationAndDeleteRemovesIt) {
    ClaudeFolder folder;
    guitest::App app = launchWithFake(folder, "echo");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"alpha");
    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    ASSERT_TRUE(turnDone(app));
    app.click("claudeNewButton");
    send(app, L"beta");
    ASSERT_TRUE(sentShows(app, "conventions=")) << conversation(app);
    ASSERT_TRUE(turnDone(app));
    ASSERT_EQ(folder.conversationFiles().size(), 2u);

    EXPECT_EQ(conversationList(app), (std::vector<std::string>{"beta *", "alpha"}));

    // Opening the older one shows it at once.
    app.openPopupBy("claudeConversationsButton");
    app.choosePopupItem("alpha");
    ASSERT_TRUE(conversationShows(app, "You:\nalpha")) << conversation(app);
    EXPECT_EQ(conversation(app).find("beta"), std::string::npos) << conversation(app);

    // Delete asks first, naming the engine's transcript it found.
    app.openPopupBy("claudeConversationsButton");
    app.choosePopupItem("Delete This Conversation...", false);   // the question comes up once the transcript is looked up
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().find("alpha") != std::string::npos; }))
        << app.messageBoxText();
    EXPECT_NE(app.messageBoxText().find("C:\\fake\\sess-1.jsonl"), std::string::npos) << app.messageBoxText();
    app.pressKey('Y');
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().empty(); }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return conversation(app).empty(); })) << conversation(app);
    EXPECT_EQ(folder.conversationFiles().size(), 1u);
    EXPECT_EQ(conversationList(app), (std::vector<std::string>{"beta"}));
    EXPECT_TRUE(outputShows(app, "deleted the conversation \"alpha\"")) << output(app);
}

TEST(CodetoolsClaudeGui, APickedModelAppliesFromTheNextTurnAndIsKeptWithTheConversation) {
    ClaudeFolder folder;
    {
        guitest::App app = launchWithFake(folder, "echo");
        openPanel(app);
        ASSERT_FALSE(HasFatalFailure());
        send(app, L"one");
        ASSERT_TRUE(sentShows(app, "resume= model=")) << conversation(app);
        ASSERT_TRUE(turnDone(app));
        app.click("claudeModel");   // focus; the keyboard picks (Default, opus, sonnet, haiku)
        app.key(VK_DOWN);
        app.key(VK_DOWN);
        ASSERT_TRUE(conversationShows(app, "Model: sonnet, from the next turn.")) << conversation(app);
        send(app, L"two");
        ASSERT_TRUE(sentShows(app, "model=sonnet", 2)) << conversation(app);
        ASSERT_TRUE(turnDone(app));
        closeIde(app);
        ASSERT_FALSE(HasFatalFailure());
    }
    ASSERT_EQ(folder.conversationFiles().size(), 1u);
    EXPECT_NE(textOfFile(folder.conversationFiles()[0]).find("\"model\": \"sonnet\""), std::string::npos);

    guitest::App app = launchWithFake(folder, "echo");
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    send(app, L"three");
    ASSERT_TRUE(sentShows(app, "resume=sess-1 model=sonnet", 3)) << "the reopened conversation starts with its model:\n" << conversation(app);
}

// ---- C-6: Claude in the Designer (docs/ide-claude-panel-plan.md, C-6) ----

namespace {

// Large enough that the Designer's canvas shows the form beside the explorer and the Claude panel.
struct DesignWindow {
    static constexpr int kWidth = 1800;
    static constexpr int kHeight = 1100;
};

// form.newui (a Frame with a controller and a label) and its controller's header.
void writeDesignProject(const ClaudeFolder& folder) {
    std::ofstream(folder.project() / "form.newui", std::ios::binary)
        << "{\n  title: \"Form\",\n"
           "  rootView: { type: \"RootView\", components: [ { type: \"FormController\", name: \"formController\" } ],\n"
           "    childViews: [ { type: \"Label\", name: \"designCaption\", text: \"Hello\",\n"
           "    layoutParams: { type: \"AnchorLayoutParams\", anchors: [\"Left\", \"Top\"], leftMargin: 20, topMargin: 20,\n"
           "                    width: 120, height: 24 } } ] }\n}\n";
    std::ofstream(folder.project() / "FormController.h", std::ios::binary)
        << "#pragma once\n#include <newui/rootcontroller.h>\n\nclass FormController : public newui::RootController\n{\n"
           "public:\n    FormController() = default;\n    using RootController::RootController;\n};\n";
}

std::string jsonPath(const fs::path& file) {
    std::string path = "\"";
    for (char c : file.string()) {
        path += c == '\\' ? std::string("\\\\") : std::string(1, c);
    }
    return path + "\"";
}

// designer_state of form.newui as compact JSON, through another MCP client.
std::string designState(guitest::McpClient& client, const fs::path& form) {
    mcp::JsonReply reply = client.call("designer_state", R"({"path":)" + jsonPath(form) + "}");
    return mcp::toJsonText(reply);
}

// Opens form.newui in a Designer tab, as Claude's open_document would.
void openDesign(guitest::McpClient& client, const fs::path& form) {
    mcp::JsonReply opened = client.call("open_document", R"({"path":)" + jsonPath(form) + "}");
    ASSERT_TRUE(opened["ok"].get_bool(false)) << mcp::toJsonText(opened);
}

} // namespace

// The exit test: "Add an OK and Cancel button bottom right" lands as one undo step in the open Designer; edit_document
// is refused on a .newui the Designer has open.
TEST(CodetoolsClaudeGui, ADesignerEditAddsOkAndCancelAsOneUndoStep) {
    ClaudeFolder folder;
    writeDesignProject(folder);
    const fs::path form = folder.project() / "form.newui";
    const std::string pipe = uniquePipe("design");
    guitest::App app = launchWithFake(folder, "designs", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    app.resizeWindow(DesignWindow::kWidth, DesignWindow::kHeight);   // the canvas beside the explorer and the panel
    guitest::McpClient client(pipe);
    openDesign(client, form);
    ASSERT_FALSE(HasFatalFailure());

    send(app, L"Add an OK and Cancel button bottom right");
    ASSERT_TRUE(conversationShows(app, "Added Button okButton to root; Added Button cancelButton to root")) << conversation(app);
    ASSERT_TRUE(turnDone(app));
    std::string state = designState(client, form);
    EXPECT_NE(state.find(R"({"name":"okButton","class":"Button","parent":"root")"), std::string::npos) << state;
    EXPECT_NE(state.find(R"({"name":"cancelButton","class":"Button","parent":"root")"), std::string::npos) << state;
    EXPECT_NE(state.find(R"("anchors":["Right","Bottom"])"), std::string::npos) << state;
    EXPECT_NE(state.find(R"("rightMargin":96)"), std::string::npos) << state;

    // edit_document would change the text under the Designer: refused.
    mcp::JsonReply refused = client.call("edit_document", R"({"path":)" + jsonPath(form) + R"(,"oldText":"Hello","newText":"Bye"})");
    EXPECT_FALSE(refused["ok"].get_bool(true));
    EXPECT_NE(std::string(refused["error"].get_c_str("")).find("open in the Designer: use the designer_* tools"), std::string::npos)
        << mcp::toJsonText(refused);

    // One Ctrl+Z takes both away; Ctrl+Y puts both back.
    app.click("workspaceCanvasWell");
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return designState(client, form).find(R"("name":"okButton")") == std::string::npos; }))
        << designState(client, form);
    EXPECT_EQ(designState(client, form).find(R"("name":"cancelButton")"), std::string::npos);
    EXPECT_NE(designState(client, form).find("designCaption"), std::string::npos) << "only Claude's step was undone";
    app.key('Y', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        const std::string now = designState(client, form);
        return now.find(R"("name":"okButton")") != std::string::npos && now.find(R"("name":"cancelButton")") != std::string::npos;
    })) << designState(client, form);
}

// "Undo this turn" after a designer_edit and a designer_wire puts back the .newui and the controller's header.
TEST(CodetoolsClaudeGui, UndoThisTurnRestoresTheDesignAndTheControllerSource) {
    ClaudeFolder folder;
    writeDesignProject(folder);
    const fs::path form = folder.project() / "form.newui";
    const fs::path header = folder.project() / "FormController.h";
    const std::string headerBefore = textOfFile(header);
    const std::string pipe = uniquePipe("designwire");
    guitest::App app = launchWithFake(folder, "designs", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    app.resizeWindow(DesignWindow::kWidth, DesignWindow::kHeight);   // the canvas beside the explorer and the panel
    guitest::McpClient client(pipe);
    openDesign(client, form);
    ASSERT_FALSE(HasFatalFailure());
    const auto headerText = [&]() {
        mcp::JsonReply reply = client.call("read_document", R"({"path":)" + jsonPath(header) + "}");
        return std::string(reply["text"].get_c_str("<no text>"));
    };

    send(app, L"add them and wire OK to close the dialog");
    ASSERT_TRUE(conversationShows(app, "Wired okButton.onClick to onOkClick")) << conversation(app);
    ASSERT_TRUE(turnDone(app));
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTurnRow"); })) << conversation(app);
    EXPECT_EQ(labelText(app, "claudeTurnText"), "Changed 2 files") << conversation(app);
    EXPECT_NE(headerText().find("onOkClick"), std::string::npos) << headerText();
    EXPECT_NE(designState(client, form).find("formController@FormController.onOkClick"), std::string::npos) << designState(client, form);

    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "[Undid the last turn: restored ")) << conversation(app);
    const std::string said = conversation(app);
    EXPECT_NE(said.find("form.newui", said.rfind("[Undid the last turn")), std::string::npos) << said;
    EXPECT_NE(said.find("FormController.h", said.rfind("[Undid the last turn")), std::string::npos) << said;
    EXPECT_EQ(said.find("changed since", said.rfind("[Undid the last turn")), std::string::npos) << said;
    const std::string state = designState(client, form);
    EXPECT_EQ(state.find(R"("name":"okButton")"), std::string::npos) << state;
    EXPECT_NE(state.find("designCaption"), std::string::npos) << state;
    EXPECT_EQ(headerText(), headerBefore);
}

// The Designer's Ask Claude: a chip with the selected control as .newui text.
TEST(CodetoolsClaudeGui, TheDesignersAskClaudeChipHoldsTheSelection) {
    ClaudeFolder folder;
    writeDesignProject(folder);
    const fs::path form = folder.project() / "form.newui";
    const std::string pipe = uniquePipe("designask");
    guitest::App app = launchWithFake(folder, "echo", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    app.resizeWindow(DesignWindow::kWidth, DesignWindow::kHeight);
    guitest::McpClient client(pipe);
    openDesign(client, form);
    ASSERT_FALSE(HasFatalFailure());

    // The first click into the Designer's window activates it; a right-click then selects the control under it and
    // opens its menu.
    app.click("workspaceCanvasWell");
    app.chooseContextMenuItem(app.find("designCaption").center(), "Ask Claude");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "claudeChip.designer.1") == "form.newui selection"; }))
        << labelText(app, "claudeChip.designer.1");
    app.click("claudeInput");   // the first click after the menu: it once went to the Designer, which kept capture
    app.type(L"what is this?");
    app.key(VK_RETURN);
    ASSERT_TRUE(sentShows(app, "## Designer selection: form.newui")) << conversation(app);
    const std::string sent = lastSent(app);
    EXPECT_NE(sent.find("designCaption"), std::string::npos) << sent;
    EXPECT_NE(sent.find("Hello"), std::string::npos) << sent;
}

// A controller header on a share is refused, never read: as an argument (the path gate). (A design whose controller's
// class the host finds on a share is refused by the Designer and the tools alike: the unit test
// AControllerHeaderOnAShareIsNeverTouched.)
TEST(CodetoolsClaudeGui, AControllerHeaderOnAShareIsRefused) {
    ClaudeFolder folder;
    const fs::path form = folder.project() / "share.newui";
    std::ofstream(form, std::ios::binary)
        << "{\n  title: \"Share\",\n"
           "  rootView: { type: \"RootView\", childViews: [ { type: \"Button\", name: \"okButton\", text: \"OK\" } ] }\n}\n";
    const std::string pipe = uniquePipe("designshare");
    guitest::App app = launchWithFake(folder, "echo", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    guitest::McpClient client(pipe);
    openDesign(client, form);
    ASSERT_FALSE(HasFatalFailure());

    mcp::JsonReply created = client.call("designer_create_controller", R"({"path":)" + jsonPath(form) +
        R"(,"className":"OtherController","header":"\\\\127.0.0.1\\x\\d.h"})");
    EXPECT_FALSE(created["ok"].get_bool(true)) << mcp::toJsonText(created);
    EXPECT_NE(std::string(created["error"].get_c_str("")).find("network share"), std::string::npos) << mcp::toJsonText(created);
    EXPECT_EQ(designState(client, form).find("OtherController"), std::string::npos) << "no component was added";
}

// designer_state lists what the controller's handlers can call: its base classes and their methods.
TEST(CodetoolsClaudeGui, TheDesignersStateListsWhatTheControllerInherits) {
    ClaudeFolder folder;
    const fs::path form = folder.project() / "form.newui";
    std::ofstream(form, std::ios::binary)
        << "{\n  title: \"Form\",\n"
           "  rootView: { type: \"RootView\", components: [ { type: \"FormController\", name: \"formController\" } ],\n"
           "    childViews: [ { type: \"Button\", name: \"okButton\", text: \"OK\" } ] }\n}\n";
    std::ofstream(folder.project() / "windowbase.h", std::ios::binary)
        << "#pragma once\nclass WindowBase\n{\npublic:\n    void closeWindow(int result);\nprotected:\n    bool modal() const;\n"
           "private:\n    void secret();\n};\n";
    std::ofstream(folder.project() / "FormController.h", std::ios::binary)
        << "#pragma once\n#include \"windowbase.h\"\n\nclass FormController : public WindowBase\n{\npublic:\n    void onOk();\n};\n";
    const std::string pipe = uniquePipe("designapi");
    guitest::App app = launchWithFake(folder, "echo", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    guitest::McpClient client(pipe);
    openDesign(client, form);
    ASSERT_FALSE(HasFatalFailure());

    const std::string state = designState(client, form);
    EXPECT_NE(state.find(R"("controllerApi":{"source":)"), std::string::npos) << state;
    EXPECT_NE(state.find(R"x({"class":"WindowBase","methods":["void closeWindow(int)","protected: bool modal() const"]})x"),
              std::string::npos) << state;
    EXPECT_EQ(state.find("secret"), std::string::npos) << "private methods are not callable from the controller";
}

// CL-5: class_edit from a turn is one undo step, answers with its diagnostics, is listed in the turn summary and in words
// on its row, and Undo this turn reverts it; a call with a refused operation changes nothing and names it; the read tools
// give the model.
TEST(CodetoolsClaudeGui, AClassEditIsOneUndoStepInTheTurnAndUndoThisTurnRevertsIt) {
    ClaudeFolder folder;
    const fs::path shapeH = folder.project() / "shape.h";
    const fs::path canvasH = folder.project() / "canvas.h";
    const std::string shapeText = "#pragma once\n\nclass Shape {\npublic:\n    double area() const;\n};\n";
    const std::string canvasText = "#pragma once\n\nclass Canvas {\npublic:\n    void draw();\n\nprivate:\n    int count_ = 0;\n};\n";
    std::ofstream(shapeH, std::ios::binary) << shapeText;
    std::ofstream(folder.project() / "shape.cpp", std::ios::binary) << "#include \"shape.h\"\n\ndouble Shape::area() const\n{\n    return 0.0;\n}\n";
    std::ofstream(canvasH, std::ios::binary) << canvasText;
    std::ofstream(folder.project() / "canvas.cpp", std::ios::binary) << "#include \"canvas.h\"\n\nvoid Canvas::draw()\n{\n    count_ = 1;\n}\n";
    const std::string pipe = uniquePipe("classes");
    guitest::App app = launchWithFake(folder, "classes", {}, pipe);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    guitest::McpClient client(pipe);
    const auto json = [](const fs::path& file) {
        std::string path = "\"";
        for (char c : file.string()) {
            path += c == '\\' ? std::string("\\\\") : std::string(1, c);
        }
        return path + "\"";
    };
    const auto text = [&](const fs::path& file) {
        mcp::JsonReply reply = client.call("read_document", R"({"path":)" + json(file) + "}");
        return std::string(reply["text"].get_c_str("<no text>"));
    };
    const auto idle = [&app]() {
        return waitFor(std::chrono::seconds(30), [&]() { return claudeStatus(app).find("working") == std::string::npos; });
    };

    // The read tools give the model once the folder is indexed.
    std::string found;
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        found = mcp::toJsonText(client.call("class_find", R"({"filter":"canvas"})"));
        return found.find(R"("name":"Canvas")") != std::string::npos;
    })) << found;
    const std::string info = mcp::toJsonText(client.call("class_info", R"({"class":"Canvas"})"));
    EXPECT_NE(info.find(R"({"name":"count_","type":"int","access":"private","initializer":"= 0")"), std::string::npos) << info;
    EXPECT_NE(info.find(R"("definition":")"), std::string::npos) << info;

    // A list of shapes Canvas owns and a virtual area: one call, two files, the turn summary, the row in words.
    send(app, L"give Canvas a list of shapes it owns, then make Shape::area virtual");
    ASSERT_TRUE(idle());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shown(app, "claudeTurnRow"); })) << conversation(app) << output(app);
    EXPECT_EQ(labelText(app, "claudeTurnText"), "Changed 2 files");
    ASSERT_TRUE(conversationShows(app, "Added field shapes_ (has many Shape, owned) to Canvas; Made Shape::area virtual")) << conversation(app);
    const std::string canvasAfter = text(canvasH);
    EXPECT_NE(canvasAfter.find("#include <memory>\n#include <vector>\n"), std::string::npos) << canvasAfter;
    EXPECT_NE(canvasAfter.find("    std::vector<std::unique_ptr<Shape>> shapes_;\n"), std::string::npos) << canvasAfter;
    EXPECT_NE(text(shapeH).find("    virtual double area() const;\n"), std::string::npos) << text(shapeH);
    // The answer, on the row: its one undo step and the diagnostics its checks found.
    {
        const std::string shown = conversation(app);
        clickConversationAt(app, shown, shown.find("Added field shapes_") + 2);
        ASSERT_TRUE(conversationShows(app, R"(\"undo\":\"Claude: Added field shapes_ (has many Shape, owned) to Canvas; Made Shape::area virtual\")"))
            << conversation(app);
        EXPECT_TRUE(conversationShows(app, R"(\"diagnostics\":[)")) << conversation(app);
    }
    // Undo this turn takes both files back.
    app.click("claudeUndoTurnButton");
    ASSERT_TRUE(conversationShows(app, "[Undid the last turn: restored ")) << conversation(app);
    EXPECT_EQ(text(canvasH), canvasText);
    EXPECT_EQ(text(shapeH), shapeText);

    // Again; this time Edit > Undo Last Class Edit takes back the whole call in one step.
    send(app, L"once more");
    ASSERT_TRUE(idle());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return text(canvasH).find("shapes_") != std::string::npos; })) << output(app);
    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return text(canvasH) == canvasText && text(shapeH) == shapeText; }))
        << text(canvasH) << text(shapeH);

    // A call with a refused operation changes nothing and says which and why.
    send(app, L"refuse: add a field, then rename a member that isn't there");
    ASSERT_TRUE(idle());
    ASSERT_TRUE(conversationShows(app, "failed")) << conversation(app);
    {
        const std::string shown = conversation(app);
        clickConversationAt(app, shown, shown.rfind("Added field int total_") + 2);
        EXPECT_TRUE(conversationShows(app, "operation 2 (rename): Shape has no member perimeter; the operations before it were taken back; nothing was changed"))
            << conversation(app);
    }
    EXPECT_EQ(text(canvasH), canvasText);
}
