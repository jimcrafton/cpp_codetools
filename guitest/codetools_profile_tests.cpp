// GUI tests of Debug > Profile (docs/profiler-plan.md, PF-1): a tiny CMake project, built for real and recorded with Visual Studio's
// collector (skipped without it). Its program does what mode.txt says: "quick" ends at once; "load" is busy in burn() until it is stopped.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <build/devenv.h>
#include <build/process.h>

#include <chrono>
#include <cstdio>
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
volatile unsigned long long kept = 0;
__declspec(noinline) void burn() {
    for (int i = 0; i < 100000; ++i) { kept = kept * 3 + 1; }
}
int main() {
    std::string mode;
    std::ifstream(MODE_FILE) >> mode;
    std::printf("mode %s\n", mode.c_str());
    std::fflush(stdout);
    if (mode != "load") { return 0; }
    const ULONGLONG end = GetTickCount64() + 120000;
    while (GetTickCount64() < end) { burn(); }
    return 0;
}
)";

class ProfileProject {
public:
    ProfileProject() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_profile_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n"
                                "target_compile_definitions(tiny PRIVATE MODE_FILE=\"${CMAKE_SOURCE_DIR}/mode.txt\")\n");
        write("main.cpp", kMain);
    }
    ~ProfileProject() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path exe(const char* preset = "ninja-debug") const { return project() / "out" / preset / "tiny.exe"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::vector<std::string> arguments() const {
        return { project().string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(),
                 "--mcp-pipe", root_.filename().string() };
    }
    // In the private state, which is beside the session file: files with that extension, or folders of a recording being made.
    std::vector<fs::path> kept(const std::string& extension) const {
        std::vector<fs::path> found;
        std::error_code ec;
        for (fs::recursive_directory_iterator at(root_ / "workspaces", ec), end; !ec && at != end; at.increment(ec)) {
            if (extension.empty() ? at->path().filename().string().rfind("recording-", 0) == 0 : at->path().extension() == extension) {
                found.push_back(at->path());
            }
        }
        return found;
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
constexpr std::chrono::seconds kProfileTime{ 60 };

bool programSays(guitest::App& app, const std::string& text, std::chrono::milliseconds timeout = kBuildTime) {
    return waitFor(timeout, [&]() { return app.textOf("programText").find(text) != std::string::npos; });
}

std::string texts(guitest::App& app) {
    return app.textOf("programText") + "\n" + app.textOf("outputText");
}

fs::path collector() {
    return build::findVisualStudio() / "Team Tools" / "DiagnosticsHub" / "Collector" / "VSDiagnostics.exe";
}

// The project's preset is a Debug one, so Profile asks first.
bool answer(guitest::App& app, const std::string& button) {
    if (!waitFor(std::chrono::seconds(20), [&]() { return app.find(button).visible; })) {
        return false;
    }
    app.click(button);
    return true;
}

std::string run(const std::vector<std::string>& args) {
    build::ProcessOptions options;
    options.args = args;
    std::vector<std::string> lines;
    std::string error;
    build::runAndCapture(options, lines, error);
    std::string all = error;
    for (const std::string& line : lines) {
        all += line + "\n";
    }
    return all;
}

} // namespace

TEST(CodetoolsProfileGui, AProductIsProfiledUntilStopProfilingAndUntilItsEnd) {
    if (!fs::exists(collector())) {
        GTEST_SKIP() << "no VSDiagnostics.exe";
    }
    ProfileProject project;
    project.write("mode.txt", "load");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    // The Products tab has rows once the project is configured.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("toolbar.build.build.configure", "enabled") == "true"; }));
    app.click("toolbar.build.build.configure");
    const std::string row = "tiny   executable";
    ASSERT_TRUE(waitFor(kBuildTime, [&]() { return app.property("buildStatus", "text").find("succeeded") != std::string::npos; }))
        << app.property("buildStatus", "text");
    app.clickSegment("explorerModes", 2);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() {
        if (!app.findRow("explorerTree", "Applications   (").expanded) {
            app.toggleRow("explorerTree", "Applications   (");
        }
        app.findRow("explorerTree", row);
        return true;
    }));
    const guitest::TreeRowInfo at = app.findRow("explorerTree", row);
    app.chooseContextMenuItem(POINT{ static_cast<LONG>(at.x + 80), static_cast<LONG>(at.y + at.h / 2) }, "Profile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("profileProblem").visible; }));
    EXPECT_NE(app.property("profileProblem", "text").find("isn't optimized"), std::string::npos) << app.property("profileProblem", "text");
    const fs::path picture = fs::temp_directory_path() / "profile_question.bmp";
    app.ask("{\"cmd\":\"screenshot\",\"name\":\"profileFooter\",\"path\":\"" + picture.generic_string() + "\"}");
    std::printf("picture: %s\n", picture.string().c_str());
    ASSERT_TRUE(answer(app, "profilePreset"));   // Add Profiling Preset
    ASSERT_TRUE(programSays(app, "mode load")) << texts(app) << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(project.project() / "CMakeUserPresets.json"));
    ::Sleep(2000);
    app.chooseMenuItem("menuBar", "Debug", "Stop Profiling");
    ASSERT_TRUE(programSays(app, "where tiny.exe spent its CPU time", kProfileTime)) << texts(app);
    ASSERT_TRUE(programSays(app, "tiny.exe!burn", std::chrono::seconds(5))) << texts(app);
    const std::string shown = app.textOf("programText");
    EXPECT_EQ(shown.find("Note: "), std::string::npos) << shown;
    EXPECT_FALSE(::DeleteFileW(project.exe("ninja-debug-profile").c_str())) << "it goes on running";
    ASSERT_EQ(project.kept(".ctprofile").size(), 1u);
    ASSERT_EQ(project.kept(".diagsession").size(), 1u);
    EXPECT_TRUE(project.kept("").empty()) << "the work folder is gone";

    // The raw recording says the same, line for line.
    const std::string raw = run({ (fs::path(CODETOOLS_EXE).parent_path() / "codetools_profile.exe").string(), "report", project.kept(".diagsession").front().string(),
                                  "--top", "20" });
    std::size_t compared = 0;
    for (std::size_t from = raw.find("%  "); from != std::string::npos; from = raw.find("%  ", from + 1)) {
        const std::size_t start = raw.rfind('\n', from) + 1;
        const std::string line = raw.substr(start, raw.find('\n', from) - start);
        EXPECT_NE(shown.find(line), std::string::npos) << line;
        ++compared;
    }
    EXPECT_GE(compared, 1u) << raw;
    app.key(VK_F5, false, true);   // Shift+F5
    ASSERT_TRUE(programSays(app, "tiny.exe stopped", std::chrono::seconds(10))) << texts(app);

    // From the menu, ended with Shift+F5: that makes the profile too. The new preset is the selected one, so nothing is asked.
    app.chooseMenuItem("menuBar", "Debug", "Profile");
    ASSERT_TRUE(waitFor(kBuildTime, [&]() {
        const std::string text = app.textOf("programText");
        return text.find("mode load") != std::string::npos && text.find("stopped") == std::string::npos;
    })) << texts(app);
    ::Sleep(1000);
    app.key(VK_F5, false, true);
    ASSERT_TRUE(programSays(app, "tiny.exe!burn", kProfileTime)) << texts(app);
    EXPECT_EQ(project.kept(".ctprofile").size(), 2u);
    EXPECT_EQ(project.kept(".diagsession").size(), 1u);
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsProfileGui, AProgramThatEndsAtOnceAndClosingWhileRecording) {
    if (!fs::exists(collector())) {
        GTEST_SKIP() << "no VSDiagnostics.exe";
    }
    ProfileProject project;
    project.write("mode.txt", "quick");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.chooseMenuItem("menuBar", "Debug", "Profile");
    ASSERT_TRUE(answer(app, "profileCancel"));
    ::Sleep(1000);
    EXPECT_FALSE(fs::exists(project.exe())) << "nothing is built or started";
    app.chooseMenuItem("menuBar", "Debug", "Profile");
    ASSERT_TRUE(answer(app, "profileAnyway"));
    ASSERT_TRUE(programSays(app, "exited with code 0")) << texts(app);
    EXPECT_FALSE(fs::exists(project.project() / "CMakeUserPresets.json"));
    // It may be over before a sample is taken.
    ASSERT_TRUE(waitFor(kProfileTime, [&]() {
        const std::string text = app.textOf("programText");
        return text.find("spent its CPU time") != std::string::npos || text.find("== not profiled: ") != std::string::npos;
    })) << texts(app);
    EXPECT_NE(app.textOf("programText").find("Note: this build isn't optimized"), std::string::npos) << texts(app);
    const std::size_t before = project.kept(".ctprofile").size();

    project.write("mode.txt", "load");
    app.chooseMenuItem("menuBar", "Debug", "Profile");
    ASSERT_TRUE(answer(app, "profileAnyway"));
    ASSERT_TRUE(programSays(app, "mode load")) << texts(app);
    ::Sleep(1000);
    const std::vector<fs::path> work = project.kept("");
    ASSERT_EQ(work.size(), 1u);
    const std::string session = work.front().filename().string().substr(std::string("recording-").size());
    const std::string status = run({ collector().string(), "status", session });
    EXPECT_NE(status.find("{" + session + "}"), std::string::npos) << status;
    ASSERT_TRUE(app.closeWindow());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return ::DeleteFileW(project.exe().c_str()) != FALSE; })) << "the program has ended too";
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return run({ collector().string(), "status", session }).find("{" + session + "}") == std::string::npos; }))
        << "nothing goes on recording";
    EXPECT_EQ(project.kept(".ctprofile").size(), before);
}
