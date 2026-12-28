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
}

// A program run without the debugger: Stop goes out by itself when it ends.
TEST(CodetoolsRunGui, StopFollowsARunProgramToItsEnd) {
    RunProject project(kMain);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    ASSERT_TRUE(textShows(app, "buildPreset", "Ninja Debug"));
    app.click("toolbar.debug.run.start");
    EXPECT_TRUE(enabledIs(app, "toolbar.debug.debug.stop", true));
    ASSERT_TRUE(waitFor(kBuildTime, [&]() { return fs::exists(project.exe()); }));
    EXPECT_TRUE(enabledIs(app, "toolbar.debug.debug.stop", false, kBuildTime));
}
