// GUI tests of the Performance panel (docs/profiler-plan.md, US-1): a tiny CMake project, built for real and started with
// Ctrl+F5. Its program does what mode.txt in the project says: "quick" ends at once; "load" starts a child that holds 50 MB
// and keeps one core busy until it is stopped. PerformanceMcp needs no mouse or keyboard: a debugged program over the IDE's pipe.

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* const kMain = R"(#include <windows.h>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
int main(int argc, char**) {
    if (argc > 1) {
        std::vector<char> held(50u << 20, 1);
        Sleep(120000);
        return held[7];
    }
    std::string mode;
    std::ifstream(MODE_FILE) >> mode;
    std::printf("mode %s\n", mode.c_str());
    std::fflush(stdout);
    if (mode != "load") { return 0; }
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string line = std::string("\"") + path + "\" child";
    STARTUPINFOA start = { sizeof(start) };
    PROCESS_INFORMATION child = {};
    CreateProcessA(nullptr, &line[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &child);
    const ULONGLONG end = GetTickCount64() + 120000;
    while (GetTickCount64() < end) {}
    return 0;
}
)";

class PerformanceProject {
public:
    PerformanceProject() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_performance_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n"
                                "target_compile_definitions(tiny PRIVATE MODE_FILE=\"${CMAKE_SOURCE_DIR}/mode.txt\")\n");
        write("main.cpp", kMain);
    }
    ~PerformanceProject() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path exe() const { return project() / "out" / "ninja-debug" / "tiny.exe"; }
    fs::path picture(const std::string& name) const { return fs::temp_directory_path() / name; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::vector<std::string> arguments() const {
        return { project().string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(),
                 "--mcp-pipe", pipe() };
    }
    std::string pipe() const { return "\\\\.\\pipe\\" + root_.filename().string(); }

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

constexpr std::chrono::minutes kBuildTime{ 3 };   // a configure and a build; the first also captures the VS environment

std::string label(guitest::App& app, const std::string& name) {
    std::string text = app.property(name, "text");   // JSON: in quotes
    return text.size() >= 2 && text.front() == '"' ? text.substr(1, text.size() - 2) : text;
}

// What a graph says of itself: "points" or "crosshair"; empty when it doesn't.
std::string graphSays(guitest::App& app, const std::string& graph, const std::string& kind) {
    for (const guitest::DrawnItem& item : app.items(graph)) {
        if (item.kind == kind) {
            return item.text;
        }
    }
    return {};
}

int points(guitest::App& app) {
    return std::atoi(graphSays(app, "usageCpuGraph", "points").c_str());
}

void screenshot(guitest::App& app, const fs::path& file) {
    app.ask("{\"cmd\":\"screenshot\",\"name\":\"usageCpuGraph\",\"path\":\"" + file.generic_string() + "\"}");
    std::printf("picture: %s\n", file.string().c_str());
}

bool programSays(guitest::App& app, const std::string& text) {
    return waitFor(kBuildTime, [&]() { return app.textOf("programText").find(text) != std::string::npos; });
}

} // namespace

TEST(CodetoolsPerformanceGui, ARunIsRecordedWhileHiddenAndShowsBothGraphsWithItsChild) {
    PerformanceProject project;
    project.write("mode.txt", "load");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.key(VK_F5, true);
    ASSERT_TRUE(programSays(app, "mode load")) << app.textOf("outputText");
    ::Sleep(4000);   // recorded with the panel hidden
    EXPECT_NE(label(app, "usageProgram"), "tiny.exe") << "it doesn't open by itself, and nothing is worked out while hidden";

    app.chooseMenuItem("menuBar", "View", "Performance");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return label(app, "usageProgram") == "tiny.exe"; })) << label(app, "usageProgram");
    EXPECT_GE(points(app), 10) << "the run from its start";
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return label(app, "usageSummary").find("2 child processes") != std::string::npos; }))
        << "tiny.exe and Windows' conhost.exe: " << label(app, "usageSummary");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return std::atof(label(app, "usageCores").c_str()) >= 0.8; })) << label(app, "usageCores");
    EXPECT_GE(std::atof(label(app, "usageMemory").c_str()), 50.0) << "the child's memory too: " << label(app, "usageMemory");

    // The crosshair is on both graphs.
    app.hoverAt(app.find("usageMemoryGraph").center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        return !graphSays(app, "usageCpuGraph", "crosshair").empty() && !graphSays(app, "usageMemoryGraph", "crosshair").empty();
    }));
    ASSERT_TRUE(app.ask("{\"cmd\":\"darkMode\",\"mode\":\"light\"}").ok());
    app.waitIdle();
    screenshot(app, project.picture("performance_light.bmp"));
    ASSERT_TRUE(app.ask("{\"cmd\":\"darkMode\",\"mode\":\"dark\"}").ok());
    app.waitIdle();
    screenshot(app, project.picture("performance_dark.bmp"));

    app.key(VK_F5, false, true);   // Shift+F5
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return label(app, "usageSummary").find("ended after") != std::string::npos; }))
        << label(app, "usageSummary");
    const int kept = points(app);
    EXPECT_GE(kept, 10) << "the graph stays";
    ::Sleep(1000);
    EXPECT_EQ(points(app), kept);
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsPerformanceGui, AProgramThatEndsAtOnceAndClosingDuringARun) {
    PerformanceProject project;
    project.write("mode.txt", "quick");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.key(VK_F5, true);
    ASSERT_TRUE(programSays(app, "exited with code 0")) << app.textOf("outputText");
    app.chooseMenuItem("menuBar", "View", "Performance");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return label(app, "usageSummary").rfind("ended", 0) == 0; })) << label(app, "usageSummary");

    project.write("mode.txt", "load");
    app.key(VK_F5, true);
    ASSERT_TRUE(programSays(app, "mode load")) << app.textOf("outputText");
    // The panel shows what it says only while it is in front: the start came back to it after the build.
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return label(app, "usageSummary").rfind("running", 0) == 0 && points(app) >= 4; }))
        << label(app, "usageSummary") << "\n" << app.textOf("programText") << "\n" << app.textOf("outputText");
    EXPECT_FALSE(::DeleteFileW(project.exe().c_str())) << "it is running";
    ASSERT_TRUE(app.closeWindow());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return ::DeleteFileW(project.exe().c_str()) != FALSE; })) << "the child has ended too";
}

// US-2: the debug fixture's "grow" mode, held at a breakpoint for a while.
TEST(PerformanceMcp, ADebuggedProgramsGrowthItsPauseAndItsMarksAreInTheReport) {
    PerformanceProject project;
    const fs::path exe = project.project() / "grow.exe";
    fs::copy_file(DEBUG_FIXTURE_EXE, exe);
    fs::copy_file(fs::path(DEBUG_FIXTURE_EXE).replace_extension(".pdb"), project.project() / fs::path(DEBUG_FIXTURE_EXE).filename().replace_extension(".pdb"));
    std::ofstream(project.project().parent_path() / "settings.json5", std::ios::binary)
        << "{ mcp: { policy: \"full\" }, performance: { openAtStart: true, countObjects: true, markOutput: \"grown to \\\\d+\" } }";
    std::size_t line = 0;
    std::ifstream source(DEBUG_FIXTURE_SOURCE);
    for (std::string text; std::getline(source, text);) {
        ++line;
        if (text.find("; // MARK_GROW") != std::string::npos) {
            break;
        }
    }

    guitest::App app(CODETOOLS_EXE, project.arguments());
    guitest::McpClient client(project.pipe());
    EXPECT_STREQ(client.call("usage_report")["state"].get_c_str(), "none");
    mcp::JsonReply launched = client.call("debug_launch", "{\"exe\":" + mcp::jsonQuote(exe.string()) + ",\"args\":\"grow\",\"timeoutMs\":20000}");
    ASSERT_TRUE(launched["ok"].get_bool(false)) << mcp::toJsonText(launched);
    // Let the IDE see the loader's stop: it looks every 50 ms.
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return std::string(client.call("usage_report")["state"].get_c_str()) == "paused"; }));
    mcp::JsonReply placed = client.call("debug_set_breakpoint", "{\"file\":" + mcp::jsonQuote(DEBUG_FIXTURE_SOURCE) + ",\"line\":" + std::to_string(line) + ",\"hitCount\":60}");
    ASSERT_TRUE(placed["ok"].get_bool(false)) << mcp::toJsonText(placed);
    mcp::JsonReply stopped = client.call("debug_continue", "{\"timeoutMs\":20000}");
    ASSERT_STREQ(stopped["state"].get_c_str(), "paused") << mcp::toJsonText(stopped);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return std::string(client.call("usage_report")["state"].get_c_str()) == "paused"; }));
    ::Sleep(1500);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return label(app, "usageSummary").rfind("paused, debugged for", 0) == 0; })) << label(app, "usageSummary");
    EXPECT_EQ(label(app, "usageProgram"), "grow.exe") << "Options said to open the panel";
    EXPECT_NE(label(app, "usageCounts").find("handles"), std::string::npos) << label(app, "usageCounts");
    EXPECT_EQ(graphSays(app, "usageCpuGraph", "pause"), "over") << "the loader's stop, then the breakpoint's";

    client.call("debug_remove_breakpoint", "{\"id\":1}");   // it stops at every hit from there on
    client.call("debug_continue", "{\"timeoutMs\":20000}");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return std::string(client.call("usage_report")["state"].get_c_str()) == "ended"; }));
    mcp::JsonReply report = client.call("usage_report", "{\"points\":20}");
    const std::string text = mcp::toJsonText(report);
    std::printf("%s\n", text.c_str());
    EXPECT_STREQ(report["program"].get_c_str(), "grow.exe");
    EXPECT_TRUE(report["debugged"].get_bool(false));
    EXPECT_GT(report["peak"]["privateBytes"].get<double>(), 130.0 * (1 << 20));
    EXPECT_GT(report["peak"]["counts"]["handles"].get<double>(), 10.0);
    const json5::value series = report["series"];
    const std::size_t steps = json5::array_view(series).size();
    ASSERT_GE(steps, 8u);
    EXPECT_LE(steps, 20u);
    EXPECT_GT(series[steps - 1]["maxPrivateBytes"].get<double>(), series[0]["maxPrivateBytes"].get<double>() + 50.0 * (1 << 20));
    const json5::value pauses = report["pauses"];
    ASSERT_EQ(json5::array_view(pauses).size(), 2u) << text;
    EXPECT_GT(pauses[1]["to"].get<double>() - pauses[1]["from"].get<double>(), 1.2);
    EXPECT_NE(text.find("\"kind\":\"breakpoint\",\"text\":\"breakpoint 1, target.cpp:" + std::to_string(line)), std::string::npos) << text;
    EXPECT_NE(text.find("grown to 1 MB"), std::string::npos) << text;
    EXPECT_NE(text.find("grown to 101 MB"), std::string::npos) << text;
    EXPECT_EQ(text.find("pid"), std::string::npos) << text;
    EXPECT_NE(app.textOf("cppEditorText").find("MARK_GROW"), std::string::npos) << "the stop's file is open";
    app.waitIdle();
    for (const char* mode : { "light", "dark" }) {
        ASSERT_TRUE(app.ask(std::string("{\"cmd\":\"darkMode\",\"mode\":\"") + mode + "\"}").ok());
        app.waitIdle();
        app.ask("{\"cmd\":\"screenshot\",\"name\":\"programUsagePanelView\",\"path\":\"" + project.picture(std::string("performance_debug_") + mode + ".bmp").generic_string() + "\"}");
    }
}

// US-2 with the mouse: a click on a mark opens its line, and a program that is attached to is measured until it is let go.
TEST(CodetoolsPerformanceGui, AClickOnAMarkOpensItsLineAndAttachingMeasuresTheProgram) {
    PerformanceProject project;
    project.write("mode.txt", "load");
    std::ofstream(project.project().parent_path() / "settings.json5", std::ios::binary) << "{ mcp: { policy: \"full\" }, performance: { markOutput: \"^mode\" } }";
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.key(VK_F5, true);
    ASSERT_TRUE(programSays(app, "mode load")) << app.textOf("outputText");
    app.chooseMenuItem("menuBar", "View", "Performance");
    const auto mark = [&app]() {
        for (const guitest::DrawnItem& item : app.items("usageMemoryGraph")) {
            if (item.kind == "mark") {
                return item;
            }
        }
        return guitest::DrawnItem();
    };
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return mark().text == "mode load"; })) << mark().text;
    app.clickAt(mark().center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.property("programScroll", "visible") == "true" && app.caret("programText").number("line") == 2; }))
        << "its line in the Program tab, after the command line: " << app.caret("programText").number("line");

    guitest::McpClient client(project.pipe());
    STARTUPINFOA start{};
    start.cb = sizeof(start);
    PROCESS_INFORMATION target{};
    std::string line = std::string("\"") + DEBUG_FIXTURE_EXE + "\" spin";
    ASSERT_TRUE(::CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &target));
    std::future<mcp::JsonReply> attached = std::async(std::launch::async, [&client, pid = target.dwProcessId]() {
        return client.call("debug_attach", "{\"timeoutMs\":20000,\"pid\":" + std::to_string(pid) + "}");
    });
    if (waitFor(std::chrono::seconds(10), [&app]() { return app.property("mcpRequestBar", "visible") == "true"; })) {
        app.click("mcpAllowButton");
    }
    const mcp::JsonReply reply = attached.get();
    EXPECT_TRUE(reply["ok"].get_bool(false)) << mcp::toJsonText(reply);
    const auto state = [&client]() { return std::string(client.call("usage_report")["state"].get_c_str()); };
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return state() == "paused"; })) << state();
    client.call("debug_continue", "{\"timeoutMs\":0}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return state() == "running" && !mcp::jget(client.call("usage_report").doc(), "latest").is_null(); })) << state();
    EXPECT_STREQ(client.call("usage_report")["program"].get_c_str(), "cppdebug_fixture.exe") << "the one started last, though tiny.exe still runs";
    app.chooseMenuItem("menuBar", "View", "Performance");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return label(app, "usageSummary").rfind("debugged for", 0) == 0; })) << label(app, "usageSummary");
    client.call("debug_break", "{\"timeoutMs\":10000}");
    client.call("debug_stop", "{\"detach\":true}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return state() == "detached"; })) << state();
    EXPECT_EQ(::WaitForSingleObject(target.hProcess, 300), static_cast<DWORD>(WAIT_TIMEOUT)) << "it runs on";
    ::TerminateProcess(target.hProcess, 0);
    ::CloseHandle(target.hProcess);
    ::CloseHandle(target.hThread);
    ASSERT_TRUE(app.closeWindow());
}
