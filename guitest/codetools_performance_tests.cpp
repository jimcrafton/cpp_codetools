// GUI tests of the Performance panel (docs/profiler-plan.md, US-1): a tiny CMake project, built for real and started with
// Ctrl+F5. Its program does what mode.txt in the project says: "quick" ends at once; "load" starts a child that holds 50 MB
// and keeps one core busy until it is stopped.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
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
                 "--mcp-pipe", root_.filename().string() };
    }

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
    app.chooseMenuItem("menuBar", "View", "Performance");   // a start brings Output's Program tab to the front
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return label(app, "usageSummary").rfind("running", 0) == 0 && points(app) >= 4; }))
        << label(app, "usageSummary") << "\n" << app.textOf("programText") << "\n" << app.textOf("outputText");
    EXPECT_FALSE(::DeleteFileW(project.exe().c_str())) << "it is running";
    ASSERT_TRUE(app.closeWindow());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return ::DeleteFileW(project.exe().c_str()) != FALSE; })) << "the child has ended too";
}
