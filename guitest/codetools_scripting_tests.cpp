// GUI tests of the Python Console panel (docs/feature-roadmap.md, feature 37, PY-0): the real interpreter, real keys.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

namespace {

namespace fs = std::filesystem;

bool waitFor(const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (done()) {
            return true;
        }
        ::Sleep(50);
    }
    return false;
}

class ScriptingGui : public testing::Test {
protected:
    ScriptingGui()
        : root_(fs::canonical(fs::temp_directory_path()) / ("codetools_gui_python_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(root_ / "folder");
        std::ofstream(root_ / "folder" / "tool.py") << "def run():\n    return 42  # note\n";
    }
    ~ScriptingGui() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    std::vector<std::string> arguments() const {
        return {(root_ / "folder").string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp"};
    }
    static std::string transcript(guitest::App& app) { return app.textOf("pythonConsoleOutput"); }
    static bool shows(guitest::App& app, const std::string& text) {
        return waitFor([&]() { return transcript(app).find(text) != std::string::npos; });
    }
    static void open(guitest::App& app) {
        app.chooseMenuItem("menuBar", "View", "Python Console");
        ASSERT_TRUE(waitFor([&]() { return app.focusedName() == "pythonConsoleInput"; })) << app.focusedName();
    }
    static void run(guitest::App& app, const std::wstring& code) {
        app.type(code);
        app.key(VK_RETURN);
    }

    fs::path root_;
};

} // namespace

TEST_F(ScriptingGui, RunsALineAndRecallsIt) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    EXPECT_EQ(transcript(app), "") << "no interpreter before the first line";
    run(app, L"print(1+1)");
    ASSERT_TRUE(shows(app, ">>> print(1+1)\n2\n")) << transcript(app);
    EXPECT_EQ(transcript(app).rfind("Python 3.13.18\n", 0), 0u) << transcript(app);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "");
    EXPECT_FALSE(app.find("pythonConsoleCancel").enabled);

    run(app, L"1/0");
    EXPECT_TRUE(shows(app, "ZeroDivisionError")) << transcript(app);
    app.key(VK_UP);
    app.key(VK_UP);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "print(1+1)");
    app.key(VK_DOWN);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "1/0");
    app.key(VK_DOWN);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "");
}

TEST_F(ScriptingGui, EscapeAndCancelStopAScriptAndTheWindowStaysAlive) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"while True: pass");
    ASSERT_TRUE(shows(app, "running...")) << transcript(app);
    app.key(VK_ESCAPE);
    ASSERT_TRUE(shows(app, "Script cancelled")) << transcript(app);

    // One that prints as fast as it can: the window still answers.
    run(app, L"while True: print('flood')");
    ASSERT_TRUE(shows(app, "flood\n")) << transcript(app);
    const auto asked = std::chrono::steady_clock::now();
    ASSERT_TRUE(app.find("pythonConsoleCancel").enabled);
    app.click("pythonConsoleCancel");
    ASSERT_TRUE(waitFor([&]() { return !app.find("pythonConsoleCancel").enabled; }));
    const auto took = std::chrono::steady_clock::now() - asked;
    RecordProperty("floodCancelMs", static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()));
    EXPECT_LT(took, std::chrono::seconds(10));
}

TEST_F(ScriptingGui, TheWindowClosesWhileAScriptRuns) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"while True: pass");
    ASSERT_TRUE(shows(app, "running...")) << transcript(app);
    EXPECT_TRUE(app.closeWindow());
}

TEST_F(ScriptingGui, APythonFileIsColored) {
    guitest::App app(CODETOOLS_EXE, arguments());
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor([&]() {
        try {
            app.doubleClickRow("explorerTree", "tool.py");
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }));
    ASSERT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("def run") != std::string::npos; }));
    ASSERT_TRUE(waitFor([&]() { return !app.textStyles("cppEditorText").objects("ranges").empty(); }));
    bool keyword = false;
    for (const guitest::Reply& range : app.textStyles("cppEditorText").objects("ranges")) {
        keyword = keyword || (range.number("start") == 0 && range.number("length") == 3 && range.text("style").find("keyword") != std::string::npos);
    }
    EXPECT_TRUE(keyword) << app.textStyles("cppEditorText").raw();
}
