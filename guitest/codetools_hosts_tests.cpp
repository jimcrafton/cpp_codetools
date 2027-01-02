// GUI tests of the remote hosts (docs/remote-host-plan.md, RH-0 to RH-4): the real IDE connects to WSL, directly and over ssh with keys made for
// the test, pushes a folder there, runs a program built here on it, and builds, runs and debugs one there.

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
    // inTerminal: where a program on the host runs.
    std::vector<std::string> arguments(const std::string& hosts, const fs::path& sshConfig = {}, bool inTerminal = true) const {
        std::ofstream(root_ / "settings.json5") << "{ remote: { hosts: \"" << hosts << "\", programsInTerminal: " << (inTerminal ? "true" : "false") << " } }\n";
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

    static bool debugger(guitest::App& app, const std::string& what) {
        return waitFor(std::chrono::seconds(60), [&]() { return app.textOf("debugStatus").find(what) != std::string::npos; });
    }
    static std::string screen(guitest::App& app) {
        std::string text;
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            text += item.kind == "line" ? item.text + "\n" : std::string();
        }
        return text;
    }
    static bool shows(guitest::App& app, const std::string& text) {
        return waitFor(std::chrono::seconds(60), [&]() { return screen(app).find(text) != std::string::npos; });
    }
    // Opens main.cpp of writeTiny(), connects, picks the host to build on, and puts a breakpoint on a line.
    void openThere(guitest::App& app, const std::string& text, int line) {
        app.clickSegment("explorerModes", 0);   // Files
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
        app.doubleClickRow("explorerTree", "main.cpp");
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == text; })) << app.textOf("cppEditorText");
        choose(app, "Connect to Host...", L"Here");
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_TRUE(questioned(app));
        app.pressKey('Y');
        ASSERT_TRUE(says(app, "Connected to Here: Linux "));
        ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("toolbar.buildHost").visible; }));
        app.click("buildHost");
        app.key(VK_DOWN);
        app.key(VK_RETURN);
        ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("buildHost") == "Here"; })) << app.textOf("buildHost");
        app.click("cppEditorText");
        app.key(VK_HOME, true);
        for (int i = 1; i < line; ++i) {
            app.key(VK_DOWN);
        }
        app.key(VK_F9);
    }
    void writeTiny(const std::string& text) const {
        std::ofstream(root_ / "folder" / "CMakeLists.txt") << "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n";
        std::ofstream(root_ / "folder" / "main.cpp", std::ios::binary) << text;
    }
    static bool canDebugThere() {
        return wslssh::hasWsl() && wslssh::outputOf("wsl.exe -e sh -c \"command -v cmake && command -v g++ && command -v gdb\"").find("gdb") != std::string::npos;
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
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl", {}, false));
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
    // Ctrl+F5 starts it where it can run.
    app.key(VK_F5, true);
    EXPECT_TRUE(says(app, "hello started on Here"));
}

// RH-3: "a compile error on Linux is a squiggle on Windows; Cancel leaves nothing running there".
TEST_F(HostsGui, ACompileErrorOnTheHostIsMarkedInTheEditorHere) {
    if (!wslssh::hasWsl() || wslssh::outputOf("wsl.exe -e sh -c \"command -v cmake && command -v g++\"").empty()) {
        GTEST_SKIP() << "no WSL, or no cmake and g++ in it";
    }
    const fs::path folder = root_ / "folder";
    std::ofstream(folder / "CMakeLists.txt") << "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n"
                                                "add_custom_target(slow COMMAND sh ${CMAKE_SOURCE_DIR}/slow.sh)\n";
    std::ofstream(folder / "slow.sh", std::ios::binary) << "sleep 7655\n";
    std::ofstream(folder / "main.cpp", std::ios::binary) << "int main() {\n#ifdef __linux__\n    return missing;\n#endif\n}\n";
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl"));
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    const std::string text = "int main() {\n#ifdef __linux__\n    return missing;\n#endif\n}\n";
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == text; })) << app.textOf("cppEditorText");
    EXPECT_FALSE(app.find("toolbar.buildHost").visible) << "there is no choice yet";
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    ASSERT_TRUE(says(app, "Connected to Here: Linux "));
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("toolbar.buildHost").visible; }));
    EXPECT_EQ(app.textOf("buildHost"), "This computer") << "only the user picks the host";

    const auto pick = [&](WORD key, const std::string& name) {
        app.click("buildHost");
        app.key(key);
        app.key(VK_RETURN);
        return waitFor(std::chrono::seconds(10), [&]() { return app.textOf("buildHost") == name; });
    };
    ASSERT_TRUE(pick(VK_DOWN, "Here")) << app.textOf("buildHost");
    app.chooseMenuItem("menuBar", "Build", "Build");
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return app.property("problemsSummary", "text").find("1 error, 0 warnings") != std::string::npos; }))
        << app.property("problemsSummary", "text") << "\n" << app.textOf("buildOutput");
    const std::string output = app.textOf("buildOutput");
    EXPECT_NE(output.find(" on Here =="), std::string::npos) << output;
    EXPECT_NE(output.find("main.cpp:3:12: error: "), std::string::npos) << output;
    // The file here, which only the host's compiler finds wrong.
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.property("cppEditorStatusProblems", "text").find("problem") != std::string::npos; }))   // clang finds it too, once it has the host's headers
        << app.property("cppEditorStatusProblems", "text");
    app.hoverText("cppEditorText", text.find("missing") + 2);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        const std::string tip = app.tooltipText();
        return tip.find("Build error: ") != std::string::npos && tip.find("was not declared in this scope") != std::string::npos;   // gcc's quotes are UTF-8
    })) << app.tooltipText();

    // Cancelled: nothing is left there. Disconnected: builds are here again.
    std::ofstream(folder / "main.cpp", std::ios::binary) << "int main() {}\n";
    std::ofstream(folder / "CMakeLists.txt") << "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_custom_target(slow ALL COMMAND sh ${CMAKE_SOURCE_DIR}/slow.sh)\n";
    app.chooseMenuItem("menuBar", "Build", "Build");
    const auto sleeps = []() { return wslssh::outputOf("wsl.exe -e pgrep -fx sleep.7655"); };
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return !sleeps().empty(); })) << app.textOf("buildOutput");
    app.click("buildCancelButton");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return sleeps().empty(); }));
    app.chooseMenuItem("menuBar", "Tools", "Disconnect from Host");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !app.find("toolbar.buildHost").visible; }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("buildHost") == "This computer"; })) << app.textOf("buildHost");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return agents().empty(); })) << agents();
}

// RH-6b: "Edit, save, and the file on the host has it; a file changed there opens the merge editor".
TEST_F(HostsGui, AFolderOnTheHostIsOpenedSavedAndMerged) {
    if (!wslssh::hasWsl()) {
        GTEST_SKIP() << "no WSL";
    }
    const auto there = [&](const std::string& script) { return wslssh::outputOf("wsl.exe -e sh -c \"cd " + home_ + " && " + script + "\""); };
    there("mkdir -p tiny/src && echo alpha > tiny/notes.txt && echo deep > tiny/src/deep.txt && ln -s notes.txt tiny/link");
    const auto argumentsInFiles = [&]() {
        const std::vector<std::string> all = arguments("Here = wsl");
        std::ofstream(root_ / "settings.json5") << "{ remote: { hosts: \"Here = wsl\" }, explorer: { defaultView: \"Files\" } }\n";
        return all;
    };
    guitest::App app(CODETOOLS_EXE, argumentsInFiles());
    const auto rows = [&]() {
        std::string text = "view " + std::to_string(static_cast<int>(app.segment("explorerModes", 0).number("selected"))) + ":\n";
        for (const guitest::TreeRowInfo& row : app.tree("explorerTree", 50).rows()) {
            text += row.text + "\n";
        }
        return text;
    };
    const auto pick = [&](const std::wstring& text) {
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("quickPickText").visible; }));
        ::Sleep(200);   // the one before is gone
        app.type(text);
        app.pressKey(VK_RETURN);   // a question may follow at once
    };
    app.chooseMenuItem("menuBar", "File", "Open Folder on Host...");
    pick(L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    pick(L"tiny");
    ASSERT_FALSE(HasFatalFailure());
    ::Sleep(500);
    pick(L"Open tiny");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.messageBoxText().find("saves into the folder on the host") != std::string::npos; })) << app.messageBoxText();
    app.pressKey('Y');
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusFolder", "text").find("tiny [Here]") != std::string::npos; }))
        << app.property("statusFolder", "text") << "\n" << app.textOf("outputText");
    EXPECT_NE(app.textOf("outputText").find("Links stay on the host: link"), std::string::npos) << app.textOf("outputText");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "notes.txt"); return true; })) << rows();
    app.doubleClickRow("explorerTree", "notes.txt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == "alpha\n"; })) << app.textOf("cppEditorText");
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.type(L"one ");
    app.key('S', true);
    ASSERT_TRUE(says(app, "Saved on Here: notes.txt"));
    EXPECT_EQ(there("cat tiny/notes.txt"), "one alpha\n");

    for (const int view : { 1, 0 }) {
        app.clickSegment("explorerModes", view);
        EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.segment("explorerModes", 0).number("selected") == view; })) << rows();
    }
    app.click("cppEditorText");
    app.key(VK_HOME, true);

    // Changed on both sides: the unsaved edits stay, and saving them asks.
    app.type(L"two ");
    there("echo theirs > tiny/notes.txt");
    const auto tab = [&]() {
        std::string text;
        for (const guitest::DrawnItem& item : app.items("documentTabs")) {
            text += item.kind == "tab" ? item.text + "\n" : "";
        }
        return text;
    };
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return tab().find("changed on Here too") != std::string::npos; })) << tab() << app.textOf("outputText");
    EXPECT_EQ(app.messageBoxText(), "");
    EXPECT_EQ(app.textOf("cppEditorText"), "two one alpha\n");
    app.key('S', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("mergeText").visible && app.property("mergeText", "text").find("Conflict 1 of 1") != std::string::npos; }))
        << app.property("statusMessage", "text");
    EXPECT_EQ(there("cat tiny/notes.txt"), "theirs\n") << "nothing is overwritten";
    EXPECT_NE(app.property("statusFolder", "text").find("1 changed on both sides"), std::string::npos) << app.property("statusFolder", "text");
    EXPECT_FALSE(app.find("mergeStage").enabled);
    bool offered = false;
    for (const guitest::DrawnItem& item : app.items("mergeTheirs")) {
        if (item.kind == "link" && item.text.find("Take") != std::string::npos) {
            app.clickAt(item.center());
            offered = true;
            break;
        }
    }
    ASSERT_TRUE(offered) << "no Take link in the host's side";
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("mergeStage").enabled; }));
    app.click("mergeStage");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == "theirs\n"; })) << app.textOf("cppEditorText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.property("statusFolder", "text") == "\"tiny [Here]\""; })) << app.property("statusFolder", "text");

    // Not only what the editors save: a tool makes, renames and deletes files in the copy.
    fs::path copy;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(root_ / "hosts")) {
        copy = entry.path().filename() == "deep.txt" ? entry.path().parent_path().parent_path() : copy;
    }
    ASSERT_FALSE(copy.empty());
    std::ofstream(copy / "made.txt", std::ios::binary) << "made\n";
    fs::rename(copy / "src" / "deep.txt", copy / "src" / "deeper.txt");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return there("cat tiny/made.txt tiny/src/deeper.txt; ls tiny/src") == "made\ndeep\ndeeper.txt\n"; })) << there("ls -R tiny");

    // Without a connection it waits, and goes once there is one.
    app.chooseMenuItem("menuBar", "Tools", "Disconnect from Host");
    ASSERT_TRUE(says(app, "Disconnected from Here."));
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.type(L"later ");
    app.key('S', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.property("statusFolder", "text").find("1 change to send") != std::string::npos; })) << app.property("statusFolder", "text");
    EXPECT_EQ(there("cat tiny/notes.txt"), "theirs\n");
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return there("cat tiny/notes.txt") == "later theirs\n"; })) << app.textOf("outputText");

    // Opened again as any folder: it is still known as the host's, and doesn't connect by itself.
    std::vector<std::string> again = argumentsInFiles();
    again.front() = copy.string();
    app.pressKey(VK_F4, false, false, true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return agents().empty(); })) << agents();
    std::ofstream(copy / "made.txt", std::ios::binary) << "while closed\n";
    guitest::App second(CODETOOLS_EXE, again);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return second.property("statusFolder", "text").find("tiny [Here] - not connected - 1 change to send") != std::string::npos; }))
        << second.property("statusFolder", "text") << "\n" << second.textOf("outputText");
    EXPECT_EQ(agents(), "");
    choose(second, "Connect to Host...", L"Here");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return there("cat tiny/made.txt") == "while closed\n"; })) << second.textOf("outputText");
    EXPECT_EQ(second.messageBoxText(), "") << "the folder knows the host";
}

// RH-6c: "git checkout in a terminal there updates explorer and tabs; edits made without a connection arrive after it" (that one is in the test above).
TEST_F(HostsGui, ACheckoutOnTheHostUpdatesTheExplorerAndTheTabs) {
    if (!wslssh::hasWsl()) {
        GTEST_SKIP() << "no WSL";
    }
    const auto there = [&](const std::string& script) { return wslssh::outputOf("wsl.exe -e sh -c \"cd " + home_ + "/tiny && " + script + "\""); };
    const std::string git = "git -c user.name=t -c user.email=t@t ";
    wslssh::outputOf("wsl.exe -e sh -c \"mkdir -p " + home_ + "/tiny\"");
    there("git init -q -b main . && echo one > notes.txt && echo old > old.txt && git add -A && " + git + "commit -qm one && git switch -qc other && git rm -q old.txt && echo two > notes.txt "
          "&& echo new > new.txt && git add -A && " + git + "commit -qm two && git switch -q main");
    const std::vector<std::string> all = arguments("Here = wsl");
    std::ofstream(root_ / "settings.json5") << "{ remote: { hosts: \"Here = wsl\" }, explorer: { defaultView: \"Files\" } }\n";
    guitest::App app(CODETOOLS_EXE, all);
    const auto pick = [&](const std::wstring& text) {
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("quickPickText").visible; }));
        ::Sleep(300);   // the one before is gone
        app.type(text);
        app.pressKey(VK_RETURN);
    };
    const auto rows = [&]() {
        std::string text;
        for (const std::string& row : app.tree("explorerTree").rowTexts()) {
            text += row.substr(0, row.find("   ")) + "\n";
        }
        return text;
    };
    app.chooseMenuItem("menuBar", "File", "Open Folder on Host...");
    pick(L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    pick(L"tiny");
    ASSERT_FALSE(HasFatalFailure());
    ::Sleep(500);
    pick(L"Open tiny");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.messageBoxText().find("saves into the folder on the host") != std::string::npos; })) << app.messageBoxText();
    app.pressKey('Y');
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return rows().find("old.txt") != std::string::npos; })) << rows() << app.textOf("outputText");
    app.doubleClickRow("explorerTree", "notes.txt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == "one\n"; })) << app.textOf("cppEditorText");

    there("git switch -q other");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText") == "two\n"; })) << app.textOf("cppEditorText") << app.textOf("outputText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return rows().find("new.txt") != std::string::npos && rows().find("old.txt") == std::string::npos; })) << rows();
    EXPECT_EQ(there("git status --porcelain"), "") << "nothing came back";
    EXPECT_EQ(app.property("statusFolder", "text"), "\"tiny [Here]\"");

    // Unsaved edits are left alone, and closed without saving they make room for the host's.
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.type(L"x");
    there("git switch -q main");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return rows().find("old.txt") != std::string::npos; })) << rows();
    EXPECT_EQ(app.textOf("cppEditorText"), "xtwo\n");
    app.pressKey('W', true);   // a menu item waits for the box to go
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().find("Save the changes to this file?") != std::string::npos; })) << app.messageBoxText();
    app.pressKey('N');
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().empty(); })) << app.messageBoxText();
    app.doubleClickRow("explorerTree", "notes.txt");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText") == "one\n"; })) << app.textOf("cppEditorText") << app.textOf("outputText");
    EXPECT_EQ(there("git status --porcelain"), "");
}

// RH-6d: "F5 stops in a program of a host folder", built in that folder, with what was just typed.
TEST_F(HostsGui, AProgramOfAHostFolderIsBuiltAndDebuggedThere) {
    if (!canDebugThere()) {
        GTEST_SKIP() << "no WSL, or no cmake, g++ and gdb in it";
    }
    const auto there = [&](const std::string& script) { return wslssh::outputOf("wsl.exe -e sh -c \"cd " + home_ + "/tiny && " + script + "\""); };
    const std::string text = "#include <cstdio>\nint main() {\n    int seven = 7;\n    std::printf(\"seven is %d\\n\", seven);\n    return 5;\n}\n";
    writeTiny(text);
    const std::string folder = (root_ / "folder").generic_string();
    wslssh::outputOf("wsl.exe -e sh -c \"mkdir -p " + home_ + "/tiny && cp $(wslpath -u '" + folder + "')/CMakeLists.txt $(wslpath -u '" + folder + "')/main.cpp " + home_ + "/tiny\"");
    there("git init -q -b main . && git add -A && git -c user.name=t -c user.email=t@t commit -qm one");
    const std::vector<std::string> all = arguments("Here = wsl", {}, false);
    std::ofstream(root_ / "settings.json5") << "{ remote: { hosts: \"Here = wsl\", programsInTerminal: false }, explorer: { defaultView: \"Files\" } }\n";
    guitest::App app(CODETOOLS_EXE, all);
    const auto pick = [&](const std::wstring& wanted) {
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("quickPickText").visible; }));
        ::Sleep(300);   // the one before is gone
        app.type(wanted);
        app.pressKey(VK_RETURN);
    };
    app.chooseMenuItem("menuBar", "File", "Open Folder on Host...");
    pick(L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    pick(L"tiny");
    ASSERT_FALSE(HasFatalFailure());
    ::Sleep(500);
    pick(L"Open tiny");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.messageBoxText().find("saves into the folder on the host") != std::string::npos; })) << app.messageBoxText();
    app.pressKey('Y');
    // The folder here, open until then, has a main.cpp too.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusFolder", "text").find("tiny [Here]") != std::string::npos; })) << app.property("statusFolder", "text");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("toolbar.buildHost").visible; })) << "it is built on its host: there is no choice";
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == text; })) << app.textOf("cppEditorText");
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    for (int i = 1; i < 4; ++i) {
        app.key(VK_DOWN);
    }
    app.key(VK_F9);
    app.key(VK_END, true);
    app.type(L"// unsaved");

    app.key(VK_F5);
    ASSERT_TRUE(debugger(app, "main.cpp:4")) << app.textOf("debugStatus") << "\n" << app.textOf("outputText") << "\n" << app.textOf("buildOutput");
    EXPECT_EQ(there("tail -n 1 main.cpp"), "// unsaved") << "F5 saves, and the build waits for it";
    EXPECT_NE(app.textOf("buildOutput").find("In " + home_ + "/tiny on Here"), std::string::npos) << app.textOf("buildOutput");
    app.key(VK_F5);
    EXPECT_TRUE(debugger(app, "Exited")) << app.textOf("debugStatus");
    EXPECT_EQ(wslssh::outputOf("wsl.exe -e ls -A " + home_ + "/.codetools"), "agent\n") << "nothing is pushed";
    EXPECT_EQ(there("git status --porcelain"), " M main.cpp\n");
    EXPECT_EQ(app.property("statusFolder", "text"), "\"tiny [Here]\"");

    // Without its host it isn't built at all, and with it again at once.
    app.chooseMenuItem("menuBar", "Tools", "Disconnect from Host");
    ASSERT_TRUE(says(app, "Disconnected from Here."));
    app.chooseMenuItem("menuBar", "Build", "Build");
    EXPECT_TRUE(says(app, "This folder is built on Here: connect first"));
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(says(app, "tiny [Here]: 0 files copied from Here, 0 sent there"));
    app.key(VK_F5, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return app.textOf("programText").find("== tiny exited with code 5") != std::string::npos; })) << app.textOf("programText") << "\n" << app.textOf("outputText");

    // It can't be built here, so Debug > Profile doesn't suggest it.
    app.key(VK_F2, false, false, true);
    EXPECT_TRUE(says(app, "programs built on Here can't be profiled"));
    EXPECT_EQ(app.textOf("outputText").find("Pick This computer"), std::string::npos) << app.textOf("outputText");
}

// RH-6e: "changes, commit, history and a push with a passphrase work on a host folder", with git there.
TEST_F(HostsGui, GitOfAHostFolderRunsThere) {
    if (!wslssh::hasWsl() || wslssh::outputOf("wsl.exe -e sh -c \"test -x $HOME/.cache/codetools-tests/sshd/root/usr/sbin/sshd && command -v git\"").empty()) {
        GTEST_SKIP() << "no git in WSL, or " << wslssh::Host::kMissing;
    }
    const auto there = [&](const std::string& script) { return wslssh::outputOf("wsl.exe -e sh -c \"cd " + home_ + "/tiny && " + script + "\""); };
    std::ofstream(root_ / "folder" / "setup.sh", std::ios::binary)
        << "git init -q -b main\ngit config user.name Me\ngit config user.email me@here\nprintf 'one\\n' > notes.txt\ngit add -A\ngit commit -qm First\n"
        << wslssh::remoteOverSsh(home_ + "/ssh", "opensesame");
    wslssh::outputOf("wsl.exe -e mkdir -p " + home_ + "/tiny");
    there("sh $(wslpath -u '" + (root_ / "folder" / "setup.sh").generic_string() + "')");
    ASSERT_EQ(there("git remote"), "origin\n");
    const std::vector<std::string> all = arguments("Here = wsl", {}, false);
    std::ofstream(root_ / "settings.json5") << "{ remote: { hosts: \"Here = wsl\" }, explorer: { defaultView: \"Files\" } }\n";
    guitest::App app(CODETOOLS_EXE, all);
    const auto pick = [&](const std::wstring& wanted) {
        ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("quickPickText").visible; }));
        ::Sleep(300);   // the one before is gone
        app.type(wanted);
        app.pressKey(VK_RETURN);
    };
    const auto branchIs = [&](const std::string& text) { return waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"" + text + "\""; }); };
    const auto changes = [&](const std::string& wanted) {
        std::string text;
        const bool same = waitFor(std::chrono::seconds(20), [&]() {
            text.clear();
            for (const guitest::DrawnItem& item : app.items("changesPanelView")) {
                text += item.kind == "heading" ? std::string() : item.kind + " " + item.text + " " + item.detail + ";";
            }
            return text == wanted;
        });
        return same ? testing::AssertionSuccess() : testing::AssertionFailure() << text << "\n" << app.textOf("outputText");
    };
    app.chooseMenuItem("menuBar", "File", "Open Folder on Host...");
    pick(L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    pick(L"tiny");
    ASSERT_FALSE(HasFatalFailure());
    ::Sleep(500);
    pick(L"Open tiny");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.messageBoxText().find("saves into the folder on the host") != std::string::npos; })) << app.messageBoxText();
    app.pressKey('Y');
    ASSERT_TRUE(branchIs("main")) << app.property("statusBranch", "text") << app.textOf("outputText");

    // A save shows up as a change; all of it is staged and committed there.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "notes.txt"); return true; }));
    app.doubleClickRow("explorerTree", "notes.txt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == "one\n"; })) << app.textOf("cppEditorText");
    app.click("cppEditorText");
    app.key(VK_END, true);
    app.type(L"two");
    app.key('S', true);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changes("unstaged notes.txt modified;"));
    app.click("gitMessage");
    app.type(L"Second");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("gitCommitAll").enabled; }));
    app.click("gitCommitAll");
    ASSERT_TRUE(changes("")) << app.messageBoxText();
    EXPECT_EQ(there("git log -1 --format=%s && git status --porcelain"), "Second\n");
    EXPECT_EQ(there("tail -n 1 notes.txt"), "two");

    // The first push asks where to; then ssh there asks, here.
    app.chooseMenuItem("menuBar", "Git", "Push");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.messageBoxText().find("Push the branch main to origin") != std::string::npos; })) << app.messageBoxText();
    app.key('Y');
    ASSERT_TRUE(asked(app, "authenticity of host")) << app.textOf("outputText");
    app.click("askPromptField");
    app.type(L"yes");
    app.click("askPromptOk");
    ASSERT_TRUE(asked(app, "passphrase")) << app.textOf("outputText");
    app.click("askPromptField");
    app.type(L"opensesame");
    app.key(VK_RETURN);
    EXPECT_TRUE(says(app, "Push done")) << app.textOf("outputText");
    EXPECT_EQ(there("git rev-parse --abbrev-ref @{u}"), "origin/main\n");
    EXPECT_EQ(app.textOf("outputText").find("opensesame"), std::string::npos);

    // What is done in a terminal there is seen, and what git does there to the files comes here.
    there("git switch -qc other && printf 'else\\n' > notes.txt && git commit -qam Third");
    EXPECT_TRUE(branchIs("other")) << app.property("statusBranch", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == "else\n"; })) << app.textOf("cppEditorText");
    app.click("statusBranch");
    pick(L"main");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(branchIs("main")) << app.property("statusBranch", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == "one\ntwo"; })) << app.textOf("cppEditorText");
    EXPECT_EQ(there("git status --porcelain"), "") << "nothing went back";

    app.chooseMenuItem("menuBar", "Git", "History");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        std::string rows;
        for (const guitest::DrawnItem& item : app.items("gitHistoryView")) {
            rows += item.text + " " + item.detail + "\n";
        }
        return rows.find("First") != std::string::npos && rows.find("Second") != std::string::npos;
    }));

    app.chooseMenuItem("menuBar", "Tools", "Disconnect from Host");
    ASSERT_TRUE(says(app, "Disconnected from Here."));
    EXPECT_TRUE(branchIs("")) << app.property("statusBranch", "text");
}

// RH-5: Linux code has no false errors while it is built on the host, and is this computer's again after that.
TEST_F(HostsGui, LinuxCodeIsReadAsTheHostReadsItWhileItBuildsThere) {
    if (!canDebugThere()) {
        GTEST_SKIP() << "no WSL, or no cmake, g++ and gdb in it";
    }
    const std::string text = "#include <sys/epoll.h>\n#include <unistd.h>\n#ifndef __linux__\nint only = ;\n#endif\nint main() {\n    return ::close(epoll_create1(EPOLL_CLOEXEC));\n}\n";
    writeTiny(text);
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl", {}, false));
    const auto problems = [&](bool some) {
        return waitFor(std::chrono::seconds(20), [&]() { return (app.property("cppEditorStatusProblems", "text").find("problem") != std::string::npos) == some; });
    };
    openThere(app, text, 1);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(problems(true)) << "nothing is known of the host's headers before its first build";
    app.chooseMenuItem("menuBar", "Build", "Build");
    EXPECT_TRUE(waitFor(std::chrono::seconds(40), [&]() { return app.textOf("outputText").find("the editors read C++ as Here does (x86_64-") != std::string::npos; })) << app.textOf("outputText");
    EXPECT_TRUE(problems(false)) << app.property("cppEditorStatusProblems", "text") << "\n" << app.textOf("buildOutput");
    app.click("buildHost");
    app.key(VK_UP);
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("buildHost") == "This computer"; })) << app.textOf("buildHost");
    EXPECT_TRUE(problems(true)) << "read as this computer does again";
}

// RH-4: "F5 stops at a breakpoint in a Linux program", built there, on the line of the file here.
TEST_F(HostsGui, AProgramBuiltOnTheHostIsDebuggedAndRunThere) {
    if (!canDebugThere()) {
        GTEST_SKIP() << "no WSL, or no cmake, g++ and gdb in it";
    }
    const std::string text = "#include <cstdio>\nint main() {\n    int seven = 7;\n    std::printf(\"seven is %d\\n\", seven);\n    return 5;\n}\n";
    writeTiny(text);
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl", {}, false));
    openThere(app, text, 4);
    ASSERT_FALSE(HasFatalFailure());

    app.key(VK_F5);
    ASSERT_TRUE(debugger(app, "main.cpp:4")) << app.textOf("debugStatus") << "\n" << app.textOf("outputText") << "\n" << app.textOf("buildOutput");
    EXPECT_NE(app.textOf("debugStatus").find("Paused"), std::string::npos) << app.textOf("debugStatus");
    app.key(VK_F10);
    EXPECT_TRUE(debugger(app, "main.cpp:5")) << app.textOf("debugStatus");
    app.key(VK_F5);
    EXPECT_TRUE(debugger(app, "Exited")) << app.textOf("debugStatus");
    EXPECT_NE(app.textOf("debugConsole").find("seven is 7"), std::string::npos) << app.textOf("debugConsole");

    app.key(VK_F5, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        const std::string output = app.textOf("programText");
        return output.find("seven is 7") != std::string::npos && output.find("== tiny exited with code 5") != std::string::npos;
    })) << app.textOf("programText") << "\n" << app.textOf("outputText");

    // Debug > Profile starts nothing there.
    const std::string before = app.textOf("programText");
    app.key(VK_F2, false, false, true);
    EXPECT_TRUE(says(app, "programs built on Here can't be profiled"));
    EXPECT_EQ(app.textOf("programText"), before);

    // Stopped with Shift+F5: nothing is left there.
    app.key(VK_F5);
    ASSERT_TRUE(debugger(app, "main.cpp:4")) << app.textOf("debugStatus");
    app.key(VK_F5, false, true);
    EXPECT_TRUE(debugger(app, "Exited")) << app.textOf("debugStatus");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return wslssh::outputOf("wsl.exe -e pgrep -f ^" + home_ + "/.codetools/work/").empty(); }));
}

// F5 on a bob program built here: it stops there on the line of the file here, which was never sent.
TEST_F(HostsGui, ABobProgramBuiltHereIsDebuggedThere) {
    const fs::path bob = fs::path(BOB_LINUX_TEST_ROOT) / "out" / "build";
    if (!canDebugThere() || !fs::exists(bob / "x64-release" / "bin" / "bobc.exe") || !fs::exists(bob / "linux-release" / "lib" / "bobDebug.py")) {
        GTEST_SKIP() << "no WSL with gdb, or no bobc with -g for Linux under " << BOB_LINUX_TEST_ROOT;
    }
    const fs::path folder = root_ / "folder";
    std::ofstream(folder / "bob.json5") << "{ bobc: \"" << (bob / "x64-release" / "bin" / "bobc.exe").generic_string()
                                        << "\", targets: [{ name: \"hello\", main: \"hello.bob\", system: \"linux\" }] }\n";
    const std::string text = "program hello, 0.1.0\n{\n    msg main: (args: array) -> int32 {\n        name := \"fido the dog\";\n        Console printLine: name;\n        return 5;\n    }\n}\n";
    std::ofstream(folder / "hello.bob", std::ios::binary) << text;
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl", {}, false));
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "hello.bob"); return true; }));
    app.doubleClickRow("explorerTree", "hello.bob");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == text; })) << app.textOf("cppEditorText");
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    ASSERT_TRUE(says(app, "Connected to Here: Linux "));
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    for (int i = 1; i < 6; ++i) {
        app.key(VK_DOWN);
    }
    app.key(VK_F9);

    app.key(VK_F5);
    ASSERT_TRUE(debugger(app, "hello.bob:6")) << app.textOf("debugStatus") << "\n" << app.textOf("outputText") << "\n" << app.textOf("buildOutput");
    EXPECT_NE(app.textOf("debugStatus").find("Paused"), std::string::npos) << app.textOf("debugStatus");
    app.key(VK_F5);
    EXPECT_TRUE(debugger(app, "Exited")) << app.textOf("debugStatus");
    EXPECT_NE(app.textOf("debugConsole").find("fido the dog"), std::string::npos) << app.textOf("debugConsole");
    EXPECT_EQ(app.textOf("outputText").find("no debug information"), std::string::npos) << app.textOf("outputText");
}

// A Windows program can't run there, so Run on Host builds it there, without the host being picked first.
TEST_F(HostsGui, RunOnHostBuildsACMakeProjectThere) {
    if (!canDebugThere()) {
        GTEST_SKIP() << "no WSL, or no cmake, g++ and gdb in it";
    }
    writeTiny("#include <cstdio>\nint main() {\n#ifdef __linux__\n    std::puts(\"built there\");\n#endif\n    return 5;\n}\n");
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl", {}, false));
    choose(app, "Connect to Host...", L"Here");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(questioned(app));
    app.pressKey('Y');
    ASSERT_TRUE(says(app, "Connected to Here: Linux "));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("outputText").find("builds still run on this computer; to build on Here") != std::string::npos; }))
        << app.textOf("outputText");
    EXPECT_EQ(app.textOf("buildHost"), "This computer");
    app.chooseMenuItem("menuBar", "Debug", "Run on Host");
    EXPECT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        const std::string output = app.textOf("programText");
        return output.find("built there") != std::string::npos && output.find("== tiny exited with code 5") != std::string::npos;
    })) << app.textOf("programText") << "\n" << app.textOf("outputText") << "\n" << app.textOf("buildOutput");
    EXPECT_EQ(app.textOf("buildHost"), "Here");

    // The next Debug > Profile says how to get back.
    app.key(VK_F2, false, false, true);
    EXPECT_TRUE(says(app, "programs built on Here can't be profiled"));
    EXPECT_TRUE(says(app, "Pick This computer in the Build Host toolbar first"));
}

// A program that reads its input, in the Terminal panel: without the debugger, and with it.
TEST_F(HostsGui, AProgramOnTheHostIsTypedToInTheTerminal) {
    if (!canDebugThere()) {
        GTEST_SKIP() << "no WSL, or no cmake, g++ and gdb in it";
    }
    const std::string text = "#include <cstdio>\nint main() {\n    char name[50] = {};\n    std::printf(\"Your name?\\n\");\n    std::scanf(\"%49s\", name);\n"
                             "    std::printf(\"Hello, %s.\\n\", name);\n    return 5;\n}\n";
    writeTiny(text);
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl"));
    openThere(app, text, 6);
    ASSERT_FALSE(HasFatalFailure());

    app.key(VK_F5, true);
    ASSERT_TRUE(shows(app, "Your name?")) << app.textOf("outputText") << "\n" << app.textOf("buildOutput");
    EXPECT_EQ(app.focusedName(), "terminalView");
    EXPECT_EQ(app.property("terminalHeading", "text"), "\"tiny on Here\"");
    app.type(L"Jo");
    app.key(VK_RETURN);
    ASSERT_TRUE(shows(app, "Hello, Jo.")) << screen(app);
    EXPECT_EQ(app.textOf("cppEditorText"), text) << "the keys went to the terminal, not to the editor F5 was pressed in";
    EXPECT_TRUE(says(app, "The program in the terminal exited with code 5"));

    app.key(VK_F5);
    // On a new screen.
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return screen(app).find("Hello") == std::string::npos && screen(app).find("Your name?") != std::string::npos; }))
        << screen(app) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    app.type(L"Al");
    app.key(VK_RETURN);
    ASSERT_TRUE(debugger(app, "main.cpp:6")) << app.textOf("debugStatus") << "\n" << screen(app);
    // The Debug panel is in front while it is stopped, and the terminal while it runs.
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("debugStatus").visible; }));
    app.type(L"x");   // the editor has the keyboard then; one character is one undo
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").size() == text.size() + 1; })) << app.textOf("cppEditorText");
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == text; })) << app.textOf("cppEditorText");
    app.key(VK_F5);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("terminalView").visible; }));
    EXPECT_TRUE(debugger(app, "Exited")) << app.textOf("debugStatus");
    EXPECT_TRUE(shows(app, "Hello, Al.")) << screen(app);

    // Stopped while it waits for input: nothing is left there, and the next one starts.
    const auto left = [&]() { return wslssh::outputOf("wsl.exe -e pgrep -f ^" + home_ + "/.codetools/work/"); };
    for (int i = 0; i < 2; ++i) {
        app.key(VK_F5, true);
        ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return !left().empty() && screen(app).find("Your name?") != std::string::npos && screen(app).find("Hello") == std::string::npos; })) << screen(app);
        app.key(VK_F5, false, true);
        EXPECT_TRUE(says(app, "The program in the terminal was stopped"));
        EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return left().empty(); })) << left();
    }
}

// A program crashes there; what WSL kept of it is opened at the line of the file here.
TEST_F(HostsGui, ACrashOnTheHostIsOpenedFromItsCoreDump) {
    if (!canDebugThere()) {
        GTEST_SKIP() << "no WSL, or no cmake, g++ and gdb in it";
    }
    if (wslssh::outputOf("wsl.exe -e cat /proc/sys/kernel/core_pattern").find("wsl-capture-crash") == std::string::npos) {
        GTEST_SKIP() << "this WSL doesn't keep crashes";
    }
    const std::string text = "int main() {\n    int seven = 7;\n    volatile int* p = nullptr;\n    *p = seven;\n    return 0;\n}\n";
    writeTiny(text);
    guitest::App app(CODETOOLS_EXE, arguments("Here = wsl"));
    openThere(app, text, 2);
    ASSERT_FALSE(HasFatalFailure());
    app.key(VK_F5, true);
    ASSERT_TRUE(says(app, "The program in the terminal exited with code 139"));
    // Its name has the program's path, and so the test's home folder.
    const std::string mine = home_.substr(home_.rfind('/') + 1);
    fs::path dump;
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        for (const fs::directory_entry& entry : fs::directory_iterator(fs::temp_directory_path() / "wsl-crashes")) {
            if (entry.path().filename().string().find(mine) != std::string::npos) {
                dump = entry.path();
            }
        }
        return !dump.empty();
    }));

    app.chooseMenuItem("menuBar", "Debug", "Open Core Dump on Host...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("quickPickText").visible; }));
    app.type(std::wstring(mine.begin(), mine.end()));
    app.key(VK_RETURN);
    EXPECT_TRUE(debugger(app, "main.cpp:4")) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    EXPECT_NE(app.textOf("debugStatus").find("SIGSEGV"), std::string::npos) << app.textOf("debugStatus");
    app.key(VK_F5);
    EXPECT_TRUE(says(app, "a core dump can't run"));
    app.key(VK_F5, false, true);
    EXPECT_TRUE(debugger(app, "Exited")) << app.textOf("debugStatus");

    app.chooseMenuItem("menuBar", "Debug", "Open Core Dump on Host...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("quickPickText").visible; }));
    app.type(L"Another");
    app.key(VK_RETURN);
    ::Sleep(500);   // the dialog
    app.type(L"/etc/passwd");
    app.key(VK_RETURN);
    EXPECT_TRUE(says(app, "core dump can't be opened")) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    std::error_code ignored;
    fs::remove(dump, ignored);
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
