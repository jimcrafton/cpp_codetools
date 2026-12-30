// GUI tests of the remote hosts (docs/remote-host-plan.md, RH-0 to RH-2): the real IDE connects to WSL, directly and over ssh with keys made for
// the test, pushes a folder there, and runs a program built here on it.

#include "GuiDriver.h"

#include <wslssh.h>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

bool waitFor(std::chrono::milliseconds timeout, const std::function<bool()>& ready) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        try {
            if (ready()) {
                return true;
            }
        } catch (const std::exception&) {   // not there yet
        }
        if (std::chrono::steady_clock::now() > end) {
            return false;
        }
        ::Sleep(50);
    }
}

class HostsGui : public testing::Test {
protected:
    HostsGui() : root_(fs::canonical(fs::temp_directory_path()) / ("codetools_gui_hosts_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(root_ / "folder");
    }
    ~HostsGui() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
        if (home_.rfind("/tmp/codetools-home-", 0) == 0) {
            wslssh::outputOf("wsl.exe -e rm -rf " + home_);
        }
    }
    // The agent goes into a home folder made for the test, not into the user's.
    static std::string makeHome() {
        std::string home = wslssh::outputOf("wsl.exe -e mktemp -d /tmp/codetools-home-XXXXXX");
        while (!home.empty() && home.back() == '\n') {
            home.pop_back();
        }
        return home;
    }
    std::vector<std::string> arguments(const std::string& hosts, const fs::path& sshConfig = {}) const {
        std::ofstream(root_ / "settings.json5") << "{ remote: { hosts: \"" << hosts << "\" } }\n";
        std::vector<std::string> args{(root_ / "folder").string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp",
                                      "--test-host-home", home_};
        if (!sshConfig.empty()) {
            args.insert(args.end(), {"--ssh-config", sshConfig.string()});
        }
        return args;
    }
    static void choose(guitest::App& app, const std::string& command, const std::wstring& host) {
        app.chooseMenuItem("menuBar", "Tools", command);
        ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("quickPickText").visible; }));
        app.type(host);
        app.key(VK_RETURN);
    }
    static testing::AssertionResult says(guitest::App& app, const std::string& text) {
        if (waitFor(std::chrono::seconds(30), [&]() { return app.property("statusMessage", "text").find(text) != std::string::npos; })) {
            return testing::AssertionSuccess();
        }
        return testing::AssertionFailure() << app.property("statusMessage", "text");
    }
    static bool questioned(guitest::App& app) {
        return waitFor(std::chrono::seconds(30), [&]() { return app.messageBoxText().find("helper program") != std::string::npos; });
    }
    // The test's agents that run on the host.
    std::string agents() const { return wslssh::outputOf("wsl.exe -e pgrep -f ^" + home_ + "/.codetools/agent/"); }
    static bool asked(guitest::App& app, const std::string& question) {
        return waitFor(std::chrono::seconds(30), [&]() { return app.property("askPromptText", "text").find(question) != std::string::npos; });
    }

    fs::path root_;
    std::string home_ = makeHome();
};

} // namespace

TEST_F(HostsGui, ConnectingToWslShowsWhatItIsAndATerminalOpensThere) {
    if (!wslssh::hasWsl()) {
        GTEST_SKIP() << "no WSL";
    }
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl; Gone = wsl no-such-distribution"));
    // Refused: nothing is put there.
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('N');
    ASSERT_TRUE(says(app, "Not connected to Here."));
    EXPECT_EQ(wslssh::outputOf("wsl.exe -e ls -A " + home_), "");

    choose(app, "Connect to Host...", L"Here");
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    ASSERT_TRUE(says(app, "Connected to Here: Linux "));
    // What the host has, through the agent.
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        const std::string output = app.textOf("outputText");
        return output.find("C++ compiler: ") != std::string::npos && output.find("CMake: ") != std::string::npos && output.find("Debugger: ") != std::string::npos;
    })) << app.textOf("outputText");
    EXPECT_NE(agents(), "");
    app.chooseMenuItem("menuBar", "Tools", "Disconnect from Host");
    ASSERT_TRUE(says(app, "Disconnected from Here."));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return agents().empty(); })) << agents();

    // The folder knows the host now, and the host has the program.
    choose(app, "Connect to Host...", L"Here");
    ASSERT_TRUE(says(app, "Connected to Here: Linux "));
    EXPECT_EQ(app.messageBoxText(), "");
    choose(app, "Connect to Host...", L"Gone");
    ASSERT_TRUE(says(app, "Can't connect to Gone: "));

    choose(app, "Open Terminal on Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("terminalView").visible; }));
    ::Sleep(1000);   // the shell starts
    app.type(L"echo $((6*7))-$(uname -s)\r");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            if (item.kind == "line" && item.text.find("42-Linux") == 0) {
                return true;
            }
        }
        return false;
    }));
}

TEST_F(HostsGui, AFolderIsPushedAndABobProgramBuiltHereRunsThere) {
    const fs::path bob = fs::path(BOB_TEST_ROOT) / "out" / "build";
    if (!wslssh::hasWsl() || !fs::exists(bob / "x64-release" / "bin" / "bobc.exe") || !fs::exists(bob / "linux-release" / "lib" / "libbobrt.a")) {
        GTEST_SKIP() << "no WSL, or no built bobc with its runtime for Linux";
    }
    const fs::path folder = root_ / "folder";
    std::ofstream(folder / "bob.json5") << "{ bobc: \"" << (bob / "x64-release" / "bin" / "bobc.exe").generic_string()
                                        << "\", targets: [{ name: \"hello\", main: \"hello.bob\", system: \"linux\" }] }\n";
    std::ofstream(folder / "hello.bob", std::ios::binary) << "program hello, 0.1.0\n{\n    msg main: (args: array) -> int32 {\n        Console printLine: \"hello from bob\";\n        return 5;\n    }\n}\n";
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl"));
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    ASSERT_TRUE(says(app, "Connected to Here: Linux "));

    app.chooseMenuItem("menuBar", "Tools", "Push to Host");
    ASSERT_TRUE(says(app, "Pushed to Here: 2 files sent, 0 deleted."));
    const std::string work = home_ + "/.codetools/work/folder-*";
    EXPECT_NE(wslssh::outputOf("wsl.exe -e sh -c \"cat " + work + "/src/hello.bob\"").find("hello from bob"), std::string::npos);
    // Someone edits it there: the next push says so and leaves it.
    wslssh::outputOf("wsl.exe -e sh -c \"echo mine > $(echo " + work + ")/src/hello.bob\"");
    app.chooseMenuItem("menuBar", "Tools", "Push to Host");
    ASSERT_TRUE(says(app, "Nothing was sent to Here: 1 file was changed there since the last push."));
    EXPECT_EQ(wslssh::outputOf("wsl.exe -e sh -c \"cat " + work + "/src/hello.bob\""), "mine\n");

    app.chooseMenuItem("menuBar", "Debug", "Run on Host");
    EXPECT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        const std::string output = app.textOf("programText");
        return output.find("hello from bob") != std::string::npos && output.find("== hello exited with code 5") != std::string::npos;
    })) << app.textOf("programText") << "\n" << app.textOf("outputText");
    // Here it can't run, and says where it can.
    app.key(VK_F5, true);
    EXPECT_TRUE(says(app, "is a program for Linux"));
}

TEST_F(HostsGui, SshsQuestionsAreAskedInTheIde) {
    const wslssh::Host server("opensesame");
    if (!server.available()) {
        GTEST_SKIP() << wslssh::Host::kMissing;
    }
    guitest::App app(CODETOOLS_EXE, arguments("Test = ssh wsltest", server.config()));

    // Cancelled: nothing is trusted.
    choose(app, "Connect to Host...", L"Test");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(asked(app, "authenticity of host"));
    app.click("askPromptCancel");
    ASSERT_TRUE(says(app, "Can't connect to Test: "));
    EXPECT_FALSE(fs::exists(server.knownHosts()));

    choose(app, "Connect to Host...", L"Test");
    ASSERT_TRUE(asked(app, "authenticity of host"));
    app.click("askPromptField");
    app.type(L"yes");
    EXPECT_EQ(app.textOf("askPromptField"), "yes") << "not a secret";
    app.click("askPromptOk");
    ASSERT_TRUE(asked(app, "passphrase"));
    app.click("askPromptField");
    app.type(L"opensesame");
    app.key(VK_RETURN);   // type() sends characters, not keys
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    ASSERT_TRUE(says(app, "Connected to Test: Linux "));
    EXPECT_TRUE(fs::exists(server.knownHosts()));
    EXPECT_EQ(app.textOf("outputText").find("opensesame"), std::string::npos);
}
