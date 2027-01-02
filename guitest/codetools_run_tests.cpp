// GUI tests of running and debugging by target (docs/ide-plan.md, I-5) and of build problems in the editor (I-4): a tiny CMake
// project in a temp folder, built for real, with real keys (F5, Ctrl+F5, Shift+F5, F9).

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class RunProject {
public:
    explicit RunProject(const std::string& mainCpp) {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_run_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(helper STATIC helper.cpp)\n"
                                "add_executable(tiny main.cpp)\ntarget_link_libraries(tiny PRIVATE helper)\n");
        write("helper.cpp", "int helper() { return 7; }\n");
        write("main.cpp", mainCpp);
    }
    ~RunProject() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path exe() const { return project() / "out" / "ninja-debug" / "tiny.exe"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::vector<std::string> arguments() const { return { project().string(), "--session", (root_ / "session.json5").string(), "--no-mcp" }; }

private:
    fs::path root_;
};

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

// A configure and a build of two files; the first also captures the VS environment.
constexpr std::chrono::minutes kBuildTime{ 3 };

bool textShows(guitest::App& app, const std::string& view, const std::string& needle, std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    return waitFor(timeout, [&]() { return app.textOf(view).find(needle) != std::string::npos; });
}

bool buildShows(guitest::App& app, const std::string& needle) {
    return waitFor(kBuildTime, [&]() { return app.property("buildStatus", "text").find(needle) != std::string::npos; });
}

void openMain(guitest::App& app, const std::string& needle) {
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(textShows(app, "cppEditorText", needle));
}

void caretTo(guitest::App& app, int line) {
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    for (int i = 1; i < line; ++i) {
        app.key(VK_DOWN);
    }
    ASSERT_EQ(line, static_cast<int>(app.caret("cppEditorText").number("line")));
}

// Prints what it was started with; "wait" as the argument: stays until it is stopped.
const char* const kMain = "#include <cstdio>\n"
                          "#include <cstdlib>\n"
                          "#include <cstring>\n"
                          "#include <direct.h>\n"
                          "#include <windows.h>\n"
                          "int helper();\n"
                          "int main(int argc, char** argv)\n"
                          "{\n"
                          "    char cwd[260] = {};\n"
                          "    int seven = helper();\n"   // line 10
                          "    const char* extra = std::getenv(\"TINY_EXTRA\");\n"
                          "    std::printf(\"helper %d arg %s extra %s\\n\", seven, argc > 1 ? argv[1] : \"-\", extra ? extra : \"-\");\n"
                          "    std::fprintf(stderr, \"cwd %s\\n\", _getcwd(cwd, 260));\n"
                          "    std::fflush(stdout);\n"
                          "    if (argc > 1 && std::strcmp(argv[1], \"wait\") == 0) { Sleep(60000); }\n"
                          "    return 3;\n"
                          "}\n";

} // namespace

TEST(CodetoolsRunGui, F5BuildsTheTargetAndStopsAtABreakpointAndShiftF5Stops) {
    RunProject project(kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    openMain(app, "helper()");
    ASSERT_FALSE(HasFatalFailure());
    caretTo(app, 10);
    ASSERT_FALSE(HasFatalFailure());
    app.key(VK_F9);
    EXPECT_FALSE(fs::exists(project.exe())) << "nothing is built or started by opening the folder";

    app.key(VK_F5);
    ASSERT_TRUE(textShows(app, "debugStatus", "Paused", kBuildTime)) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    EXPECT_TRUE(textShows(app, "debugStatus", "main.cpp:10")) << app.textOf("debugStatus");
    app.key(VK_F5, false, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("debugStatus").find("Paused") == std::string::npos; }));
    EXPECT_TRUE(fs::exists(project.exe()));
}

TEST(CodetoolsRunGui, CtrlF5ShowsTheProgramsOutputWithTheTargetsLaunchSettings) {
    RunProject project(kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    openMain(app, "helper()");
    ASSERT_FALSE(HasFatalFailure());

    app.key(VK_F5, true);
    ASSERT_TRUE(textShows(app, "programText", "exited with code 3", kBuildTime)) << app.textOf("programText") << "\n" << app.textOf("outputText");
    std::string output = app.textOf("programText");
    EXPECT_NE(output.find("helper 7 arg - extra -"), std::string::npos) << output;
    EXPECT_NE(output.find("cwd " + project.exe().parent_path().string()), std::string::npos) << "stderr too, in the exe's folder:\n" << output;
    EXPECT_TRUE(app.find("programText").visible);
    EXPECT_EQ(app.textOf("outputText").find("helper 7"), std::string::npos) << "its own tab";

    // Launch Settings...: kept for the target, in the folder's .codetools.
    app.chooseMenuItem("menuBar", "Debug", "Launch Settings...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("launchArgs").visible; }));
    app.click("launchArgs");
    app.type(L"wait");
    app.click("launchCwd");
    app.type(L"no such folder");
    app.click("launchEnv");
    app.type(L"TINY_EXTRA=from settings");
    app.click("launchSave");
    EXPECT_NE(app.property("launchHint", "text").find("No such folder"), std::string::npos) << app.property("launchHint", "text");
    app.click("launchCwd");
    app.key('A', true);
    app.type(L".");   // the opened folder
    app.click("launchSave");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        try {
            app.find("launchArgs");
            return false;
        } catch (const std::exception&) {
            return true;
        }
    }));

    app.key(VK_F5, true);
    ASSERT_TRUE(textShows(app, "programText", "helper 7 arg wait extra from settings", kBuildTime)) << app.textOf("programText");
    EXPECT_TRUE(textShows(app, "programText", "cwd " + project.project().string() + "\n")) << app.textOf("programText");
    app.key(VK_F5, false, true);   // Shift+F5
    EXPECT_TRUE(textShows(app, "programText", "tiny.exe stopped")) << app.textOf("programText");

    // Closing the IDE ends a running program: its exe can be deleted.
    app.key(VK_F5, true);
    ASSERT_TRUE(waitFor(kBuildTime, [&]() {   // the last run's text is there until this one starts
        const std::string text = app.textOf("programText");
        return text.find("stopped") == std::string::npos && text.find("helper 7 arg wait") != std::string::npos;
    })) << app.textOf("programText");
    EXPECT_FALSE(::DeleteFileW(project.exe().c_str())) << "it is running";
    ASSERT_TRUE(app.closeWindow());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return ::DeleteFileW(project.exe().c_str()) != FALSE; }));
    std::ifstream in(project.project() / ".codetools" / "workspace.json5", std::ios::binary);
    const std::string kept((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(kept.find("TINY_EXTRA=from settings"), std::string::npos) << kept;
}

TEST(CodetoolsRunGui, ACompileErrorStartsNothingAndIsMarkedInTheEditorUntilACleanBuild) {
    // Only cl.exe sees this error: libclang, which makes the editor's own marks, defines __clang__.
    const std::string bad = "int helper();\n"
                            "\n"
                            "#ifndef __clang__\n"
                            "#error only the compiler says so\n"
                            "#endif\n"
                            "int main() { return helper(); }\n";
    RunProject project(bad);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    openMain(app, "#error");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(app.property("cppEditorStatusProblems", "text").find("problem"), std::string::npos);

    app.key(VK_F5);
    ASSERT_TRUE(buildShows(app, "failed")) << app.property("buildStatus", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("problemsTable").visible; }));
    EXPECT_EQ(1, static_cast<int>(app.table("problemsTable").number("rowCount"))) << app.table("problemsTable").raw();
    EXPECT_TRUE(textShows(app, "outputText", "not started, the build did not succeed"));
    EXPECT_EQ(app.textOf("debugStatus").find("Running"), std::string::npos) << app.textOf("debugStatus");
    EXPECT_FALSE(fs::exists(project.exe()));

    // Its mark: the line, and the message in a tooltip.
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.property("cppEditorStatusProblems", "text").find("1 problem") != std::string::npos;
    })) << app.property("cppEditorStatusProblems", "text");
    app.hoverText("cppEditorText", bad.find("#error") + 2);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        const std::string tip = app.tooltipText();
        return tip.find("Build error C1189") != std::string::npos && tip.find("only the compiler says so") != std::string::npos;
    })) << "tooltip: " << app.tooltipText();

    // It moves with an edit above it, and the arrow goes to its line.
    caretTo(app, 1);
    ASSERT_FALSE(HasFatalFailure());
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {   // the status row counts again once the colors have followed the edit
        app.click("cppEditorNextProblem");
        return static_cast<int>(app.caret("cppEditorText").number("line")) == 5;
    }))
        << "caret line " << app.caret("cppEditorText").number("line");

    // Clicking the problem still opens the file at the line the compiler named.
    app.clickTableRow("problemsTable", "C1189");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return static_cast<int>(app.caret("cppEditorText").number("line")) == 4; }));

    // Commented out in the editor (building saves it): the clean build takes the mark away.
    caretTo(app, 5);
    ASSERT_FALSE(HasFatalFailure());
    app.type(L"//");
    app.key('B', true, true);
    ASSERT_TRUE(buildShows(app, "succeeded")) << app.property("buildStatus", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.property("cppEditorStatusProblems", "text").find("problem") == std::string::npos;
    })) << app.property("cppEditorStatusProblems", "text");
    EXPECT_EQ(app.textOf("debugStatus").find("Running"), std::string::npos) << "a plain build starts nothing";
}

namespace {

bool enabledIs(guitest::App& app, const std::string& view, bool enabled, std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    return waitFor(timeout, [&]() { return app.find(view).enabled == enabled; });
}

} // namespace

// The Build toolbar (docs/feature-roadmap.md 39, TB-1): the lists, Build, and Cancel in the toolbar and beside the output.
TEST(CodetoolsRunGui, TheBuildToolbarBuildsCancelsAndPicksTheTarget) {
    RunProject project(kMain);
    // A configure long enough to be cancelled.
    std::ofstream(project.project() / "CMakeLists.txt", std::ios::app) << "if(EXISTS \"${CMAKE_SOURCE_DIR}/slow\")\n"
        "  execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 60)\nendif()\n";
    project.write("slow", "");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    ASSERT_TRUE(textShows(app, "buildPreset", "Ninja Debug")) << app.textOf("buildPreset");
    ASSERT_TRUE(enabledIs(app, "toolbar.build.build.build", true));
    EXPECT_FALSE(app.find("toolbar.build.build.cancel").enabled);
    EXPECT_FALSE(app.find("buildCancelButton").visible);

    app.click("toolbar.build.build.configure");
    EXPECT_TRUE(enabledIs(app, "toolbar.build.build.cancel", true));
    EXPECT_TRUE(enabledIs(app, "toolbar.build.build.build", false));
    EXPECT_FALSE(app.find("buildPreset").enabled);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("buildCancelButton").visible; }));
    app.click("buildCancelButton");
    ASSERT_TRUE(enabledIs(app, "toolbar.build.build.build", true, std::chrono::seconds(60))) << app.property("buildStatus", "text");
    EXPECT_FALSE(app.find("toolbar.build.build.cancel").enabled);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("buildCancelButton").visible; }));

    fs::remove(project.project() / "slow");
    app.click("toolbar.build.build.build");
    ASSERT_TRUE(buildShows(app, "Build succeeded")) << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(project.exe()));
    app.click("buildTarget");
    app.key(VK_ESCAPE);   // the list closed, the control focused
    app.key(VK_DOWN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("buildTarget").rfind("All targets", 0) != 0; })) << app.textOf("buildTarget");
}

// A part of the status bar.
bool paneShows(guitest::App& app, const std::string& pane, const std::string& needle, std::chrono::seconds timeout = std::chrono::seconds(20)) {
    return waitFor(timeout, [&]() { return app.property(pane, "text").find(needle) != std::string::npos; });
}

// The Debug toolbar: steps only while stopped, one button that starts and continues, Restart.
TEST(CodetoolsRunGui, TheDebugToolbarFollowsTheDebugger) {
    RunProject project(kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    const std::string bar = "toolbar.debug.";
    for (const char* command : { "debug.break", "debug.stop", "debug.restart", "debug.stepOver", "debug.stepInto", "debug.stepOut", "debug.toggleBreakpoint" }) {
        EXPECT_TRUE(enabledIs(app, bar + command, false)) << command << ": nothing is debugged, nothing is open";
    }
    const auto tooltipIs = [&](const std::string& command, const std::string& text) {
        app.hoverAt(app.find("buildStatus").center());
        app.hoverAt(app.find(bar + command).center());
        return waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText() == text; });
    };
    EXPECT_TRUE(tooltipIs("debug.continue", "Start Debugging (F5)")) << app.tooltipText();
    openMain(app, "helper()");
    ASSERT_FALSE(HasFatalFailure());
    caretTo(app, 10);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(enabledIs(app, bar + "debug.toggleBreakpoint", true));
    app.click(bar + "debug.toggleBreakpoint");

    app.click(bar + "debug.continue");
    EXPECT_TRUE(enabledIs(app, bar + "debug.stop", true)) << "while it builds";
    ASSERT_TRUE(textShows(app, "debugStatus", "main.cpp:10", kBuildTime)) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    ASSERT_TRUE(enabledIs(app, bar + "debug.stepOver", true));
    EXPECT_TRUE(paneShows(app, "statusDebug", "Paused: tiny.exe")) << app.property("statusDebug", "text");
    EXPECT_FALSE(app.find(bar + "debug.break").enabled);
    EXPECT_FALSE(app.find(bar + "run.start").enabled);
    EXPECT_TRUE(tooltipIs("debug.continue", "Continue (F5)")) << app.tooltipText();
    app.click(bar + "debug.stepOver");
    ASSERT_TRUE(textShows(app, "debugStatus", "main.cpp:11")) << app.textOf("debugStatus");

    ASSERT_TRUE(enabledIs(app, bar + "debug.restart", true));
    app.click(bar + "debug.restart");
    ASSERT_TRUE(textShows(app, "debugStatus", "main.cpp:10", kBuildTime)) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    ASSERT_TRUE(enabledIs(app, bar + "debug.continue", true));
    app.click(bar + "debug.stop");
    EXPECT_TRUE(enabledIs(app, bar + "debug.stepOver", false));
    EXPECT_TRUE(enabledIs(app, bar + "debug.stop", false));
    EXPECT_TRUE(enabledIs(app, bar + "run.start", true));
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.property("statusDebug", "text") == "\"\""; })) << app.property("statusDebug", "text");
}

// A program run without the debugger: the status bar names it, and Stop goes out by itself when it ends.
TEST(CodetoolsRunGui, StopFollowsARunProgramToItsEnd) {
    RunProject project("#include <chrono>\n#include <thread>\nint main()\n{\n    std::this_thread::sleep_for(std::chrono::seconds(4));\n    return 3;\n}\n");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    ASSERT_TRUE(textShows(app, "buildPreset", "Ninja Debug"));
    app.click("toolbar.debug.run.start");
    EXPECT_TRUE(enabledIs(app, "toolbar.debug.debug.stop", true));
    ASSERT_TRUE(waitFor(kBuildTime, [&]() { return fs::exists(project.exe()); }));
    EXPECT_TRUE(paneShows(app, "statusDebug", "Running tiny.exe", kBuildTime)) << app.property("statusDebug", "text");
    EXPECT_TRUE(enabledIs(app, "toolbar.debug.debug.stop", false, kBuildTime));
    EXPECT_TRUE(paneShows(app, "statusMessage", "tiny.exe exited with code 3")) << app.property("statusMessage", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.property("statusDebug", "text") == "\"\""; })) << app.property("statusDebug", "text");
}

// Running from the Products tab (docs/ide-plan.md): a product is started, debugged and built whatever target is selected.
namespace {

const char* const kTree = "explorerTree";

// The Products tab with a product's row in sight: its heading opened if it is closed.
bool showProduct(guitest::App& app, const std::string& heading, const std::string& product) {
    app.clickSegment("explorerModes", 2);
    return waitFor(std::chrono::seconds(30), [&]() {
        if (!app.findRow(kTree, heading + "   (").expanded) {
            app.toggleRow(kTree, heading + "   (");
        }
        app.findRow(kTree, product);
        return true;
    });
}

// A second program beside `tiny`, and the build tree configured so that the Products tab has rows.
void openProducts(guitest::App& app, const RunProject& project) {
    std::ofstream(project.project() / "CMakeLists.txt", std::ios::app) << "add_executable(second second.cpp)\n";
    project.write("second.cpp", "#include <cstdio>\nint main(int argc, char** argv)\n{\n    std::printf(\"second ran %s\\n\", argc > 1 ? argv[1] : \"-\");\n"
                                "    return 5;\n}\n");
    ASSERT_TRUE(enabledIs(app, "toolbar.build.build.configure", true));
    app.click("toolbar.build.build.configure");
    ASSERT_TRUE(buildShows(app, "succeeded")) << app.property("buildStatus", "text");
    ASSERT_TRUE(showProduct(app, "Applications", "second   executable")) << ::testing::PrintToString(app.tree(kTree).rowTexts());
}

POINT rowPoint(guitest::App& app, const std::string& text) {
    const guitest::TreeRowInfo row = app.findRow(kTree, text);
    return POINT{ static_cast<LONG>(row.x + 80), static_cast<LONG>(row.y + row.h / 2) };
}

// The row's buttons: 0 the edge one (debug), 1 the one before it (run).
POINT rowButton(guitest::App& app, const std::string& text, int fromEdge) {
    const guitest::TreeRowInfo row = app.findRow(kTree, text);
    const double scale = row.h / 22.0;   // ExplorerController::kRowHeight
    return POINT{ static_cast<LONG>(row.x + row.w - (8.0 + 9.0 + 18.0 * fromEdge) * scale), static_cast<LONG>(row.y + row.h / 2) };
}

bool dialogOpen(guitest::App& app, const std::string& field) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.find(field).visible; });
}

} // namespace

TEST(CodetoolsRunGui, AProductRunsFromItsRowAndTheSelectedTargetStays) {
    RunProject project(kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    openProducts(app, project);
    ASSERT_FALSE(HasFatalFailure());
    const std::string target = app.textOf("buildTarget");
    const fs::path second = project.exe().parent_path() / "second.exe";

    app.chooseContextMenuItem(rowPoint(app, "second   executable"), "Start Without Debugging");
    ASSERT_TRUE(textShows(app, "programText", "exited with code 5", kBuildTime)) << app.textOf("programText") << "\n" << app.textOf("outputText");
    EXPECT_NE(app.textOf("programText").find("second ran -"), std::string::npos) << app.textOf("programText");
    EXPECT_TRUE(fs::exists(second));
    EXPECT_FALSE(fs::exists(project.exe())) << "only that product is built";
    EXPECT_EQ(app.textOf("buildTarget"), target);

    // A library has no way to start; the reason is in the item.
    ASSERT_TRUE(showProduct(app, "Libraries", "helper   "));
    EXPECT_THROW(app.chooseContextMenuItem(rowPoint(app, "helper   "), "Start Debugging (a library, not a program)"), std::exception);
    app.closeMenu();

    // The buttons say what they do, and act on their row.
    const POINT run = rowButton(app, "tiny   executable", 1);
    app.hoverAt(rowPoint(app, "tiny   executable"));
    app.hoverAt(run);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText() == "Start Without Debugging"; })) << app.tooltipText();
    app.hoverAt(rowButton(app, "tiny   executable", 0));
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText() == "Start Debugging"; })) << app.tooltipText();
    app.clickAt(run);
    ASSERT_TRUE(textShows(app, "programText", "exited with code 3", kBuildTime)) << app.textOf("programText") << "\n" << app.textOf("outputText");
    EXPECT_EQ(app.textOf("buildTarget"), target);

    app.chooseContextMenuItem(rowPoint(app, "second   executable"), "Set as Startup Target");
    EXPECT_TRUE(textShows(app, "buildTarget", "second")) << app.textOf("buildTarget");
}

TEST(CodetoolsRunGui, AProductIsDebuggedFromItsRowAndFillsStartDebugging) {
    RunProject project(kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    openProducts(app, project);
    ASSERT_FALSE(HasFatalFailure());
    openMain(app, "helper()");
    ASSERT_FALSE(HasFatalFailure());
    caretTo(app, 10);
    ASSERT_FALSE(HasFatalFailure());
    app.key(VK_F9);
    ASSERT_TRUE(showProduct(app, "Applications", "tiny   executable"));

    // Its launch settings, then Start Debugging... with the row selected: its program and its arguments.
    app.chooseContextMenuItem(rowPoint(app, "tiny   executable"), "Launch Settings...");
    ASSERT_TRUE(dialogOpen(app, "launchArgs"));
    app.click("launchArgs");
    app.type(L"from-row");
    app.click("launchSave");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        try {
            app.find("launchArgs");
            return false;
        } catch (const std::exception&) {
            return true;
        }
    }));
    app.clickRow(kTree, "tiny   executable");
    app.chooseMenuItem("menuBar", "Debug", "Start Debugging...");
    ASSERT_TRUE(dialogOpen(app, "exeInput"));
    ASSERT_NE(app.textOf("exeInput").find("tiny.exe"), std::string::npos) << app.textOf("exeInput") << "\n" << app.textOf("outputText");
    EXPECT_EQ(app.textOf("argsInput"), "from-row");
    EXPECT_NE(app.property("sourceLabel", "text").find("From the Products tab: tiny"), std::string::npos) << app.property("sourceLabel", "text");
    EXPECT_FALSE(fs::exists(project.exe()));
    app.click("startButton");   // "Build first" is on: it isn't built
    ASSERT_TRUE(textShows(app, "debugStatus", "main.cpp:10", kBuildTime)) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    app.key(VK_F5, false, true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("debugStatus").find("Paused") == std::string::npos; }));

    ASSERT_TRUE(showProduct(app, "Applications", "tiny   executable"));
    app.chooseContextMenuItem(rowPoint(app, "tiny   executable"), "Start Debugging");
    EXPECT_TRUE(textShows(app, "debugStatus", "main.cpp:10", kBuildTime)) << app.textOf("debugStatus") << "\n" << app.textOf("outputText");
    app.key(VK_F5, false, true);
}

TEST(CodetoolsRunGui, ABobProductRunsAndIsDebuggedFromItsRow) {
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
    RunProject project(kMain);
    fs::remove(project.project() / "CMakeLists.txt");
    fs::remove(project.project() / "CMakePresets.json");
    project.write("bob.json5", "{\n  bobc: \"" + bobc.generic_string() + "\",\n  profiles: { debug: { flags: [\"-O0\"] } },\n"
                               "  targets: [{ name: \"three\", main: \"three.bob\" }, { name: \"four\", main: \"four.bob\" }],\n}\n");
    project.write("three.bob", "program three, 0.1.0\n{\n    msg main -> int32 {\n        n := 3;\n        return n;\n    }\n}\n");
    project.write("four.bob", "program four, 0.1.0\n{\n    msg main -> int32 {\n        n := 4;\n        return n;\n    }\n}\n");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    ASSERT_TRUE(textShows(app, "buildPreset", "debug")) << app.textOf("buildPreset");
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow(kTree, "four.bob"); return true; }));
    app.doubleClickRow(kTree, "four.bob");
    ASSERT_TRUE(textShows(app, "cppEditorText", "program four"));
    caretTo(app, 5);
    ASSERT_FALSE(HasFatalFailure());
    app.key(VK_F9);
    ASSERT_TRUE(showProduct(app, "Applications", "four   ")) << ::testing::PrintToString(app.tree(kTree).rowTexts());
    const std::string target = app.textOf("buildTarget");

    app.chooseContextMenuItem(rowPoint(app, "three   "), "Start Without Debugging");
    ASSERT_TRUE(textShows(app, "programText", "exited with code 3", kBuildTime)) << app.textOf("programText") << "\n" << app.textOf("outputText");
    app.clickAt(rowButton(app, "four   ", 0));
    ASSERT_TRUE(textShows(app, "debugStatus", "four.bob:5", kBuildTime)) << app.textOf("debugStatus") << "\n" << app.textOf("buildOutput");
    EXPECT_EQ(app.textOf("buildTarget"), target);
    app.key(VK_F5, false, true);
}

// libclang's own "crash now" pragma: the file is left alone until its text changes, and the IDE goes on.
TEST(CodetoolsRunGui, ACrashInLibclangStopsOneFileUntilItsTextChanges) {
    RunProject project(std::string("#pragma clang __debug parser_crash\n") + kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    const auto noticeShows = [&](bool shown) {
        return waitFor(std::chrono::seconds(30), [&]() {
            return app.find("editorNotice").visible == shown &&
                   (!shown || app.property("editorNoticeText", "text").find("C++ analysis stopped for this file: libclang crashed") != std::string::npos);
        });
    };
    openMain(app, "helper()");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(noticeShows(true)) << app.textOf("outputText");
    EXPECT_TRUE(textShows(app, "outputText", "libclang crashed (")) << app.textOf("outputText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").raw().find("libclang crashed") != std::string::npos; }))
        << app.table("problemsTable").raw();

    app.click("editorNoticeAction");   // Try again: the same text, the same crash
    EXPECT_TRUE(waitFor(std::chrono::seconds(30), [&]() {
        const std::string output = app.textOf("outputText");
        const std::size_t first = output.find("libclang crashed (");
        return first != std::string::npos && output.find("libclang crashed (", first + 1) != std::string::npos;
    })) << app.textOf("outputText");
    ASSERT_TRUE(noticeShows(true));

    caretTo(app, 1);
    ASSERT_FALSE(HasFatalFailure());
    app.type(L"//");
    EXPECT_TRUE(noticeShows(false)) << app.textOf("outputText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").raw().find("libclang crashed") == std::string::npos; }));
    app.key('S', true);   // nothing to ask about on closing
    ASSERT_TRUE(app.closeWindow());
}
