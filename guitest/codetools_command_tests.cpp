// GUI tests of terminal_run (docs/feature-roadmap.md, feature 38, TM-3): commands in the Terminal panel's Claude tab, asked about on
// the IDE's bar. The panel's Claude is the fake sidecar's "commands" scenario; an outside client talks to the pipe itself.

#include "McpTestClient.h"   // before windows.h (GuiDriver.h): json5 uses std::max
#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <tlhelp32.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

bool waitFor(const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (done()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(50);
    }
    return false;
}

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '\n') {
            out += "\\n";
            continue;
        }
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

// Processes named `name` whose parents lead to `ancestor`.
std::size_t descendants(unsigned long ancestor, const std::wstring& name) {
    std::vector<PROCESSENTRY32W> all;
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL more = ::Process32FirstW(snapshot, &entry); more; more = ::Process32NextW(snapshot, &entry)) {
        all.push_back(entry);
    }
    ::CloseHandle(snapshot);
    std::size_t count = 0;
    for (const PROCESSENTRY32W& process : all) {
        unsigned long at = _wcsicmp(process.szExeFile, name.c_str()) == 0 ? process.th32ParentProcessID : 0;
        for (int depth = 0; at != 0 && depth < 12; ++depth) {
            if (at == ancestor) {
                ++count;
                break;
            }
            unsigned long parent = 0;
            for (const PROCESSENTRY32W& other : all) {
                parent = other.th32ProcessID == at ? other.th32ParentProcessID : parent;
            }
            at = parent;
        }
    }
    return count;
}

class CommandGui : public testing::Test {
protected:
    CommandGui()
        : root_(fs::canonical(fs::temp_directory_path()) / ("codetools_gui_command_" + std::to_string(::GetTickCount64()))),
          pipe_("\\\\.\\pipe\\codetools-guitest-command-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(::GetTickCount64())) {
        fs::create_directories(folder());
        fs::create_directories(root_ / "other");
        write("notes.txt", "old text\n");
    }
    ~CommandGui() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path folder() const { return root_ / "folder"; }
    fs::path settings() const { return root_ / "settings.json5"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(folder() / name, std::ios::binary) << text; }
    std::string privateText() const {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root_ / "workspaces", ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename() == "private.json5") {
                std::ifstream in(it->path(), std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
        }
        return {};
    }

    guitest::App launch(const std::string& settingsText = "", bool claude = false) const {
        std::ofstream(settings(), std::ios::binary) << settingsText;
        std::vector<std::string> args{folder().string(), "--session", (root_ / "session.json5").string(), "--settings", settings().string(),
                                      "--mcp-pipe", pipe_};
        if (claude) {
            for (const std::string& arg : {std::string("--claude-tool-log"), (root_ / "tool-log").string(), std::string("--claude-sidecar"),
                                           std::string(FAKE_SIDECAR_EXE), std::string("--claude-scenario"), std::string("commands"),
                                           std::string("--claude-account-reply"), (root_ / "account.json").string()}) {
                args.push_back(arg);
            }
        }
        return guitest::App(CODETOOLS_EXE, args);
    }

    static bool visible(guitest::App& app, const std::string& name) {
        try {
            return app.find(name).visible;
        } catch (const std::exception&) {
            return false;
        }
    }
    static bool asking(guitest::App& app) { return app.property("mcpRequestBar", "visible") == "true"; }
    // The question's text: the command, then its notes.
    static std::string question(guitest::App& app) {
        std::string text;
        for (const guitest::DrawnItem& item : app.items("mcpRequestCommandText")) {
            text += item.text + "\n";
        }
        return text;
    }
    static std::string screen(guitest::App& app, const std::string& view = "terminalView") {
        std::string text;
        for (const guitest::DrawnItem& item : app.items(view)) {
            text += item.kind == "line" ? item.text + "\n" : "";
        }
        return text;
    }
    static std::string tabs(guitest::App& app) {
        std::string text;
        for (const guitest::DrawnItem& item : app.items("terminalTabs")) {
            text += item.kind == "tab" ? (item.selected ? "[" + item.text + "]" : item.text) + " " : "";
        }
        return text;
    }

    // ---- the panel's Claude ----

    static void openPanel(guitest::App& app) {
        app.chooseMenuItem("menuBar", "Claude", "Open Panel");
        ASSERT_TRUE(waitFor([&]() { return visible(app, "claudeInput"); }));
    }
    static void send(guitest::App& app, const std::wstring& prompt) {
        app.click("claudeInput");
        app.type(prompt);
        app.key(VK_RETURN);
    }
    static std::size_t turns(guitest::App& app) {
        const std::string text = app.textOf("claudeConversation");
        std::size_t count = 0;
        for (std::size_t at = 0; (at = text.find("Hello from the fake.", at)) != std::string::npos; ++at) {
            ++count;
        }
        return count;
    }
    // Sends a command, answers the question with `button` ("": none must come), and gives what the conversation got.
    static std::string say(guitest::App& app, const std::wstring& prompt, const std::string& button, std::string* asked = nullptr) {
        const std::size_t before = turns(app);
        const std::size_t from = app.textOf("claudeConversation").size();
        send(app, prompt);
        if (!button.empty()) {
            if (!waitFor([&]() { return asking(app); })) {
                ADD_FAILURE() << "not asked";
                return app.textOf("claudeConversation");
            }
            if (asked != nullptr) {
                *asked = question(app);
            }
            app.click(button);
        }
        EXPECT_TRUE(waitFor([&]() { return turns(app) > before; }, std::chrono::seconds(40))) << (asking(app) ? "it asked" : "no answer");
        const std::string text = app.textOf("claudeConversation");
        return text.substr(from < text.size() ? from : 0);
    }
    static bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

    // ---- an outside client ----

    static std::string text(const mcp::JsonReply& reply) { return mcp::toJsonText(reply); }
    static mcp::JsonReply answered(guitest::App& app, guitest::McpClient& client, const std::string& args, const std::string& button,
                                   std::string* asked = nullptr) {
        std::future<mcp::JsonReply> reply = std::async(std::launch::async, [&client, args]() { return client.call("terminal_run", args); });
        if (waitFor([&]() { return asking(app); })) {
            if (asked != nullptr) {
                *asked = question(app);
            }
            app.click(button);
        } else {
            ADD_FAILURE() << "not asked about " << args;
        }
        return reply.get();
    }
    static std::string command(const std::string& line, const std::string& more = "") { return "{\"command\":" + quoted(line) + more + "}"; }

    const fs::path root_;
    const std::string pipe_;
};

} // namespace

TEST_F(CommandGui, ClaudeAsksThenRunsInItsOwnTab) {
    ::SetEnvironmentVariableA("ANTHROPIC_API_KEY", "sk-guitest-not-a-key");   // the IDE starts with it
    guitest::App app = launch("", true);
    ::SetEnvironmentVariableA("ANTHROPIC_API_KEY", nullptr);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());

    std::string asked;
    std::string got = say(app, L"Write-Output \"key=[$env:ANTHROPIC_API_KEY]\"; (Get-Location).Path; cmd /c exit 7", "mcpAllowButton", &asked);
    EXPECT_TRUE(has(asked, "Write-Output \"key=[$env:ANTHROPIC_API_KEY]\"; (Get-Location).Path; cmd /c exit 7")) << asked;
    EXPECT_TRUE(has(asked, "Runs in PowerShell, in " + folder().string())) << asked;
    EXPECT_FALSE(has(asked, "Always allow")) << "more than a program and its arguments: " << asked;
    EXPECT_TRUE(has(got, "\"exitCode\":7")) << got;
    EXPECT_TRUE(has(got, "key=[]")) << "without the credentials: " << got;
    EXPECT_EQ(tabs(app), "PowerShell [Claude] ");
    EXPECT_TRUE(has(screen(app), folder().string())) << screen(app);
    EXPECT_TRUE(has(app.property("terminalHeading", "text"), "PowerShell> Write-Output")) << app.property("terminalHeading", "text");
    EXPECT_NE(app.focusedName(), "terminalView") << "the tab comes to the front without the keyboard";

    got = say(app, L"Write-Output second", "mcpDenyButton");
    EXPECT_TRUE(has(got, "declined")) << got;
    EXPECT_FALSE(has(screen(app), "second")) << screen(app);

    // The same tab again. Enter in it starts no shell.
    say(app, L"Write-Output third", "mcpAllowButton");
    EXPECT_EQ(tabs(app), "PowerShell [Claude] ");
    EXPECT_TRUE(has(screen(app), "third") && !has(screen(app), "key=")) << screen(app);
    app.click("terminalView");
    app.key(VK_RETURN);
    ::Sleep(1000);
    EXPECT_TRUE(has(screen(app), "third")) << screen(app);
    EXPECT_EQ(descendants(app.processId(), L"powershell.exe"), 0u);
}

TEST_F(CommandGui, AlwaysAllowIsForExactlyThatCommandHereUntilRemoved) {
    guitest::App app = launch("", true);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    const std::wstring entry = L"ping -n 1 127.0.0.1";
    std::string asked;
    std::string got = say(app, entry, "mcpAlwaysAllowButton", &asked);
    EXPECT_TRUE(has(asked, "whatever the next build makes") && has(asked, "Claude can change the sources")) << asked;
    EXPECT_TRUE(has(got, "\"exitCode\":0")) << got;
    EXPECT_TRUE(waitFor([&]() { return has(privateText(), "ping -n 1 127.0.0.1"); })) << privateText();
    for (const auto& file : fs::recursive_directory_iterator(folder())) {
        EXPECT_NE(file.path().filename(), "private.json5") << "never in the project";
    }

    got = say(app, L"ping  -n \"1\" 127.0.0.1", "");
    EXPECT_TRUE(has(got, "\"exitCode\":0")) << got;
    for (const std::wstring& more : std::vector<std::wstring>{entry + L" & echo x", entry + L"; echo x", entry + L" > f.txt", L"ping -n 1 127.0.0.1 -4", L"ping -n 1"}) {
        got = say(app, more, "mcpDenyButton");
        EXPECT_TRUE(has(got, "declined")) << got;
    }

    app.chooseMenuItem("menuBar", "Tools", "Options...");
    ASSERT_TRUE(waitFor([&]() { return visible(app, "optionsSearch"); }));
    app.clickRow("optionsTree", "Commands");
    ASSERT_TRUE(waitFor([&]() { return visible(app, "optionReset.allowedCommand.0"); }));
    app.click("optionReset.allowedCommand.0");
    EXPECT_TRUE(waitFor([&]() { return !visible(app, "optionReset.allowedCommand.0"); }));
    EXPECT_FALSE(has(privateText(), "ping -n 1")) << "at once, not with OK: " << privateText();
    app.click("optionsCancel");
    ASSERT_TRUE(waitFor([&]() { return !visible(app, "optionsSearch"); }));
    got = say(app, entry, "mcpDenyButton");
    EXPECT_TRUE(has(got, "declined")) << got;
}

TEST_F(CommandGui, FilesACommandChangesAreReloadedAndListed) {
    guitest::App app = launch("", true);
    guitest::McpClient client(pipe_);
    client.call("open_document", "{\"path\":" + quoted((folder() / "notes.txt").string()) + "}");
    ASSERT_TRUE(waitFor([&]() { return has(app.textOf("cppEditorText"), "old text"); }));
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    say(app, L"Set-Content notes.txt 'new text'; Set-Content made.txt x; mkdir .git | Out-Null; Set-Content .git\\index x", "mcpAllowButton");
    EXPECT_TRUE(has(app.textOf("cppEditorText"), "new text")) << app.textOf("cppEditorText");
    const std::string conversation = app.textOf("claudeConversation");
    EXPECT_TRUE(has(conversation, "Changed by a command (Undo this turn leaves these): made.txt, notes.txt.")) << conversation;
    EXPECT_TRUE(has(app.property("claudeTurnText", "text"), "2 files changed by a command")) << app.property("claudeTurnText", "text");
    EXPECT_FALSE(visible(app, "claudeUndoTurnButton")) << "nothing of Claude's own to undo";

    // Unsaved edits are the user's to keep.
    client.call("edit_document", "{\"path\":" + quoted((folder() / "notes.txt").string()) + R"(,"oldText":"new text","newText":"my edit"})");
    const std::size_t before = turns(app);
    send(app, L"Set-Content notes.txt 'theirs'");
    ASSERT_TRUE(waitFor([&]() { return asking(app); }));
    app.click("mcpAllowButton");
    ASSERT_TRUE(waitFor([&]() { return has(app.messageBoxText(), "unsaved edits"); }));
    app.pressKey('N');   // No: keep them
    EXPECT_TRUE(waitFor([&]() { return app.messageBoxText().empty(); }));
    EXPECT_TRUE(waitFor([&]() { return turns(app) > before; }));
    EXPECT_TRUE(waitFor([&]() { return has(app.textOf("cppEditorText"), "my edit"); })) << app.textOf("cppEditorText");
}

TEST_F(CommandGui, CancelStopsWhatTerminalRunStarted) {
    guitest::App app = launch("", true);
    openPanel(app);
    ASSERT_FALSE(HasFatalFailure());
    std::string got = say(app, L"start ping -t 127.0.0.1", "mcpAllowButton");
    EXPECT_TRUE(has(got, "\"running\":true")) << got;
    ASSERT_TRUE(waitFor([&]() { return descendants(app.processId(), L"PING.EXE") == 1; }));
    got = say(app, L"ping -n 1 127.0.0.1", "");
    EXPECT_TRUE(has(got, "already running")) << got;
    got = say(app, L"cancel", "");
    EXPECT_TRUE(has(got, "\"wasRunning\":true") && has(got, "\"stopped\":\"cancelled\"")) << got;
    EXPECT_TRUE(waitFor([&]() { return descendants(app.processId(), L"PING.EXE") == 0; }));
    got = say(app, L"cancel", "");
    EXPECT_TRUE(has(got, "\"wasRunning\":false")) << got;
}

TEST_F(CommandGui, AnOutsideClientIsAskedAtTheFullPolicyToo) {
    guitest::App app = launch("{ mcp: { policy: \"full\" }, terminal: { profiles: \"Mine = cmd.exe /k; PowerShell\" } }");
    guitest::McpClient client(pipe_);
    ASSERT_TRUE(waitFor([&]() { return fs::path(client.call("ide_status")["folder"].get_c_str()).filename() == "folder"; }));

    std::string asked;
    mcp::JsonReply reply = answered(app, client, command("cmd /c exit 5"), "mcpAllowButton", &asked);
    EXPECT_EQ(reply["exitCode"].get<double>(), 5.0) << text(reply);
    reply = answered(app, client, command("echo a & exit 6", R"(,"profile":"command prompt")"), "mcpAllowButton", &asked);
    EXPECT_TRUE(has(asked, "Runs in Command Prompt")) << asked;
    EXPECT_EQ(reply["exitCode"].get<double>(), 6.0) << text(reply);
    EXPECT_STREQ(reply["output"].get_c_str(), "a") << text(reply);
    reply = answered(app, client, command("dir \\\\server\\share\n# \xE2\x80\xAEx"), "mcpDenyButton", &asked);
    EXPECT_TRUE(has(asked, "dir \\\\server\\share<U+000A># <U+202E>x")) << asked;
    EXPECT_TRUE(has(asked, "sends your Windows sign-in")) << asked;
    EXPECT_FALSE(reply["ok"].get_bool(true));

    // Not asked at all.
    const auto refused = [&](const std::string& args, const std::string& why) {
        mcp::JsonReply answer = client.call("terminal_run", args);
        EXPECT_TRUE(has(text(answer), why)) << text(answer);
        EXPECT_FALSE(answer["ok"].get_bool(true)) << text(answer);
    };
    refused(command("echo x", R"(,"profile":"Mine")"), "not in \\\"Mine\\\"");
    refused(command("echo a\necho b", R"(,"profile":"Command Prompt")"), "one line");
    refused(command("echo " + std::string(3000, 'x')), "too long to show");
    refused(command("echo x", R"(,"timeoutSeconds":0)"), "timeoutSeconds");
    refused(command("  "), "no command");
    EXPECT_TRUE(has(text(client.call("run_command", R"({"id":"view.terminal"})")), "only the user may run view.terminal"));

    // A time limit, and an answer that comes while it runs.
    reply = answered(app, client, command("ping -t 127.0.0.1", R"(,"timeoutSeconds":2)"), "mcpAllowButton");
    EXPECT_STREQ(reply["stopped"].get_c_str(), "timed out") << text(reply);
    reply = answered(app, client, command("Write-Output one; Start-Sleep 3; Write-Output two; exit 4", R"(,"wait":false)"), "mcpAllowButton");
    EXPECT_TRUE(reply["running"].get_bool(false)) << text(reply);
    reply = client.call("terminal_output", R"({"waitSeconds":20,"maxChars":5})");
    EXPECT_EQ(reply["exitCode"].get<double>(), 4.0) << text(reply);
    EXPECT_STREQ(reply["output"].get_c_str(), "e\ntwo") << text(reply);
    EXPECT_TRUE(reply["startLeftOut"].get_bool(false)) << text(reply);

    // Another folder opened between the question and the answer.
    std::future<mcp::JsonReply> pending = std::async(std::launch::async, [&]() { return client.call("terminal_run", command("Set-Content made.txt x")); });
    ASSERT_TRUE(waitFor([&]() { return asking(app); }));
    guitest::McpClient second(pipe_);
    second.call("open_folder", "{\"path\":" + quoted((root_ / "other").string()) + "}");
    app.click("mcpAllowButton");
    reply = pending.get();
    EXPECT_TRUE(has(text(reply), "another folder is open now")) << text(reply);
    EXPECT_FALSE(fs::exists(folder() / "made.txt") || fs::exists(root_ / "other" / "made.txt"));
}

TEST_F(CommandGui, TheUsersOwnTerminalIsLeftAlone) {
    guitest::App app = launch();
    guitest::McpClient client(pipe_);
    app.chooseMenuItem("menuBar", "View", "Terminal");
    ASSERT_TRUE(waitFor([&]() { return has(screen(app), "PS "); })) << screen(app);
    // Once always allowed there is no question, so the user is still typing when it runs.
    mcp::JsonReply done = answered(app, client, command("ping -n 2 127.0.0.1"), "mcpAlwaysAllowButton");
    EXPECT_EQ(done["exitCode"].get<double>(), 0.0) << text(done);
    app.chooseMenuItem("menuBar", "View", "Terminal");
    EXPECT_EQ(tabs(app), "[PowerShell] Claude ") << "a shell of the user's, not Claude's tab";
    ASSERT_EQ(app.focusedName(), "terminalView");
    app.type(L"echo mi");
    std::future<mcp::JsonReply> reply = std::async(std::launch::async, [&]() { return client.call("terminal_run", command("ping -n 2 127.0.0.1")); });
    ASSERT_TRUE(waitFor([&]() { return descendants(app.processId(), L"PING.EXE") == 1; }));
    app.type(L"ne");
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor([&]() { return has(screen(app), "\nmine\n"); })) << screen(app);
    EXPECT_EQ(tabs(app), "[PowerShell] Claude ");
    EXPECT_FALSE(asking(app));
    done = reply.get();
    EXPECT_TRUE(has(done["output"].get_c_str(), "127.0.0.1")) << text(done);

    // Closing Claude's tab ends what runs in it, and only that.
    reply = std::async(std::launch::async, [&]() { return client.call("terminal_run", command("ping -t 127.0.0.1")); });
    ASSERT_TRUE(waitFor([&]() { return asking(app); }));
    app.click("mcpAllowButton");
    ASSERT_TRUE(waitFor([&]() { return descendants(app.processId(), L"PING.EXE") == 1; }));
    for (const guitest::DrawnItem& item : app.items("terminalTabs")) {
        if (item.kind == "close" && item.text == "Claude") {
            app.clickAt(POINT{static_cast<LONG>(item.x + item.w / 2), static_cast<LONG>(item.y + item.h / 2)});
        }
    }
    done = reply.get();
    EXPECT_STREQ(done["stopped"].get_c_str(), "stopped by the user") << text(done);
    EXPECT_EQ(descendants(app.processId(), L"PING.EXE"), 0u);
    EXPECT_EQ(tabs(app), "[PowerShell] ");
    EXPECT_EQ(descendants(app.processId(), L"powershell.exe"), 1u);
}
