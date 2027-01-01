// GUI tests of the IDE's debugger: codetools.exe with the debug fixture's folder open and --debug-exe set, driven with
// real keys (F9/F5/F10/F11). They check that ordinary debugging still finds the fixture's PDBs (beside the exe, never
// from a recorded path that is not local): breakpoints bind, stops report file:line, the stack has lines.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

namespace {

namespace fs = std::filesystem;

// The session file, in a temp folder removed again.
class DebugSessionFile {
public:
    explicit DebugSessionFile(const std::string& json5) {
        dir_ = fs::temp_directory_path() / ("codetools_gui_debug_" + std::to_string(::GetTickCount64()));
        fs::create_directories(dir_);
        std::ofstream(path(), std::ios::binary) << json5;
    }
    ~DebugSessionFile() {
        std::error_code ignored;
        fs::remove_all(state(), ignored);   // the fixture is in the source tree
        fs::remove_all(dir_, ignored);
    }
    fs::path path() const { return dir_ / "session.json5"; }
    // What the IDE keeps in the fixture's folder.
    static fs::path state() { return fs::path(DEBUG_FIXTURE_SOURCE).parent_path() / ".codetools"; }

private:
    fs::path dir_;
};

guitest::App launchOnFixture(const DebugSessionFile& session) {
    std::error_code ignored;
    fs::remove_all(DebugSessionFile::state(), ignored);   // what a run that was cut short left
    return guitest::App(CODETOOLS_EXE, { fs::path(DEBUG_FIXTURE_SOURCE).parent_path().string(), "--session", session.path().string(),
                                         "--no-mcp", "--debug-exe", DEBUG_FIXTURE_EXE });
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

std::uint32_t lineOf(const char* file, const std::string& marker) {
    std::ifstream in(file);
    std::string text;
    std::uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

std::string status(guitest::App& app) {
    return app.textOf("debugStatus");
}

bool statusShows(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(20), [&]() { return status(app).find(needle) != std::string::npos; });
}

// Opens `name` from the explorer (the fixture folder lists its files at the top) and waits for `marker` in the editor.
void openSource(guitest::App& app, const std::string& name, const std::string& marker) {
    app.clickSegment("explorerModes", 0);   // Files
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

// Caret to `line`, then F9.
void breakpointAt(guitest::App& app, std::uint32_t line) {
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    for (std::uint32_t i = 1; i < line; ++i) {
        app.key(VK_DOWN);
    }
    ASSERT_EQ(static_cast<int>(line), static_cast<int>(app.caret("cppEditorText").number("line")));
    app.key(VK_F9);
}

// The Call Stack rows' text, one row per line.
std::string stackText(guitest::App& app) {
    std::string text;
    for (const guitest::Reply& row : app.table("debugStack").objects("rows")) {
        text += row.text("text") + "\n";
    }
    return text;
}

const char* const kNoSymbols = "not loading symbols";

} // namespace

TEST(CodetoolsDebugGui, F9F5F11F10StopOnTheFixturesLinesWithAFullStack) {
    const std::uint32_t callLine = lineOf(DEBUG_FIXTURE_SOURCE, "MARK_CALL");
    const std::uint32_t sumLine = lineOf(DEBUG_FIXTURE_SOURCE, "MARK_SUM");
    const std::uint32_t afterLine = lineOf(DEBUG_FIXTURE_SOURCE, "MARK_AFTER");
    ASSERT_NE(callLine, 0u);
    DebugSessionFile session("{}");
    guitest::App app = launchOnFixture(session);
    openSource(app, "target.cpp", "MARK_CALL");
    breakpointAt(app, callLine);

    app.key(VK_F5);   // not debugging: starts the --debug-exe launch and runs to the breakpoint
    ASSERT_TRUE(statusShows(app, "Paused")) << status(app);
    EXPECT_NE(status(app).find("cppdebug_fixture!main  target.cpp:" + std::to_string(callLine)), std::string::npos) << status(app);

    app.key(VK_F11);   // into compute()
    ASSERT_TRUE(statusShows(app, "cppdebug_fixture!compute  target.cpp:")) << status(app);
    // From the entry line, step over until the MARK_SUM line (at most a few lines: the brace, the declaration).
    for (int i = 0; i < 4 && status(app).find("target.cpp:" + std::to_string(sumLine)) == std::string::npos; ++i) {
        const std::string before = status(app);
        app.key(VK_F10);
        // Stopped on the next line: in between it says Running with the old line, and another F10 then could step twice.
        waitFor(std::chrono::seconds(10), [&]() {
            const std::string now = status(app);
            return now != before && now.find("Paused") == 0 && now.find("  target.cpp:") != std::string::npos;
        });
    }
    ASSERT_NE(status(app).find("compute  target.cpp:" + std::to_string(sumLine)), std::string::npos) << status(app);
    app.key(VK_F10);
    EXPECT_TRUE(statusShows(app, "compute  target.cpp:" + std::to_string(afterLine))) << status(app);

    // Both of the fixture's frames have source lines; the debugger never said it skipped symbols.
    const std::string stack = stackText(app);
    EXPECT_NE(stack.find("compute"), std::string::npos) << stack;
    EXPECT_NE(stack.find("target.cpp:" + std::to_string(afterLine)), std::string::npos) << stack;
    EXPECT_NE(stack.find("main"), std::string::npos) << stack;
    EXPECT_NE(stack.find("target.cpp:" + std::to_string(callLine)), std::string::npos) << stack;
    EXPECT_EQ(app.textOf("debugConsole").find(kNoSymbols), std::string::npos) << app.textOf("debugConsole");

    app.key(VK_F5);   // continue: runs to the end
    EXPECT_TRUE(statusShows(app, "Exited")) << status(app);
}

// The fixture's "dll" mode loads cppdebug_fixture_dll.dll after the launch: a breakpoint set before it binds when it loads.
TEST(CodetoolsDebugGui, ABreakpointInALaterDllBindsWhenItLoads) {
    const std::uint32_t dllLine = lineOf(DEBUG_FIXTURE_DLL_SOURCE, "MARK_DLL");
    ASSERT_NE(dllLine, 0u);
    // A session from before per-folder state: its launch moves to its folder's.
    DebugSessionFile session("{ folder: \"" + fs::path(DEBUG_FIXTURE_SOURCE).parent_path().generic_string() + "\", debugArgs: \"dll\" }");
    guitest::App app = launchOnFixture(session);
    openSource(app, "dll.cpp", "MARK_DLL");
    breakpointAt(app, dllLine);

    app.key(VK_F5);
    ASSERT_TRUE(statusShows(app, "Paused")) << status(app);
    EXPECT_NE(status(app).find("cppdebug_fixture_dll!dll_work  dll.cpp:" + std::to_string(dllLine)), std::string::npos) << status(app);
    const std::string stack = stackText(app);
    EXPECT_NE(stack.find("dll_work"), std::string::npos) << stack;
    EXPECT_NE(stack.find("main"), std::string::npos) << stack;
    EXPECT_NE(stack.find("target.cpp:"), std::string::npos) << "the exe's frame has its line too:\n" << stack;
    EXPECT_EQ(app.textOf("debugConsole").find(kNoSymbols), std::string::npos) << app.textOf("debugConsole");

    app.key(VK_F5);
    EXPECT_TRUE(statusShows(app, "Exited")) << status(app);
}

// B-6's exit test: F5 on a bob target builds it with -g (its profile has none, which the output says), stops in the
// message with bob's names in the stack and what starts the program behind one row; then a trap stops at its own line.
TEST(CodetoolsDebugGui, ABobProgramStopsInItsMessageAndAtItsTrap) {
    fs::path bobc;
    for (const char* build : { "x64-release", "x64-debug" }) {
        const fs::path candidate = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        if (bobc.empty() && fs::exists(candidate)) {
            bobc = candidate;
        }
    }
    if (bobc.empty()) {
        GTEST_SKIP() << "no built bobc under " << BOB_TEST_ROOT;
    }
    const fs::path project = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_bobdebug_" + std::to_string(::GetTickCount64()));
    fs::create_directories(project);
    struct Remove {
        fs::path dir;
        ~Remove() {
            std::error_code ignored;
            fs::remove_all(dir, ignored);
        }
    } remove{ project };
    std::ofstream(project / "bob.json5", std::ios::binary)
        << "{\n  bobc: \"" << bobc.generic_string() << "\",\n  profiles: { debug: { flags: [\"-O0\"] } },\n"
        << "  targets: [{ name: \"shapes\", main: \"shapes.bob\" }],\n}\n";
    std::ofstream(project / "shapes.bob", std::ios::binary)
        << "program shapes, 0.1.0\n{\n    class Shape {\n        public { label: string := \"box\"; }\n\n"
        << "        msg areaOf: (w: int32) scale: (n: int32) -> int32 {\n            area := w * n;\n            return area + 1;\n        }\n    }\n\n"
        << "    msg main -> int32 {\n        shape := Shape label: \"box\";\n        shape areaOf: 3 scale: 4;\n"
        << "        shape areaOf: 2147483647 scale: 2;\n        return 0;\n    }\n}\n";
    const std::string source = (project / "shapes.bob").string();
    const std::uint32_t areaLine = lineOf(source.c_str(), "area := ");
    DebugSessionFile session("{}");
    guitest::App app(CODETOOLS_EXE, { project.string(), "--session", session.path().string(), "--no-mcp" });
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("buildPreset").find("debug") != std::string::npos; }));
    openSource(app, "shapes.bob", "program shapes");
    breakpointAt(app, areaLine);

    app.key(VK_F5);
    ASSERT_TRUE(waitFor(std::chrono::minutes(1), [&]() {
        return status(app).find("Paused") != std::string::npos || app.textOf("buildOutput").find("Build failed") != std::string::npos;
    }));
    ASSERT_NE(status(app).find("Paused"), std::string::npos)
        << status(app) << "\n" << app.textOf("buildOutput");
    EXPECT_NE(app.textOf("buildOutput").find("profile 'debug' has no -g"), std::string::npos) << app.textOf("buildOutput");
    EXPECT_NE(status(app).find("shapes.bob:" + std::to_string(areaLine)), std::string::npos) << status(app);
    std::string stack = stackText(app);
    EXPECT_NE(stack.find("Shape>>areaOf:scale:"), std::string::npos) << stack;
    EXPECT_NE(stack.find("main"), std::string::npos) << stack;
    EXPECT_NE(stack.find("External code ("), std::string::npos) << stack;
    EXPECT_EQ(stack.find("BaseThreadInitThunk"), std::string::npos) << stack;
    app.clickTableRow("debugStack", "External code (");
    EXPECT_NE(stackText(app).find("BaseThreadInitThunk"), std::string::npos) << stackText(app);
    app.clickTableRow("debugStack", "External code (");
    EXPECT_EQ(stackText(app).find("BaseThreadInitThunk"), std::string::npos) << stackText(app);

    app.click("cppEditorText");
    app.key(VK_F5);   // the second call, at the same line
    ASSERT_TRUE(statusShows(app, "Paused")) << status(app);
    app.key(VK_F5);   // 2147483647 * 2 traps there
    ASSERT_TRUE(statusShows(app, "integer overflow")) << status(app);
    EXPECT_NE(status(app).find("shapes.bob:" + std::to_string(areaLine)), std::string::npos) << status(app);
    const guitest::Reply table = app.table("debugStack");
    const std::size_t active = static_cast<std::size_t>(table.number("activeRow"));
    ASSERT_LT(active, table.objects("rows").size()) << table.raw();
    EXPECT_NE(table.objects("rows")[active].text("text").find("Shape>>areaOf:scale:"), std::string::npos) << table.raw();
    app.key(VK_F5);
    EXPECT_TRUE(statusShows(app, "Exited")) << status(app);
}
