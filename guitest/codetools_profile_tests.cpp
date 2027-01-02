// GUI tests of Debug > Profile and the Profile tab (docs/profiler-plan.md, PF-1 to PF-3). The ProfileTab and Mcp ones show a stored profile; the others record: a tiny CMake project, built for real and recorded with Visual Studio's
// collector (skipped without it). Its program does what mode.txt says: "quick" ends at once; "load" is busy in burn() until it is stopped.

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <bcrypt.h>

#include <gtest/gtest.h>

#include <build/devenv.h>
#include <build/process.h>

#include <profile/profile.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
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
    void writeSettings(const std::string& text) const { std::ofstream(root_ / "settings.json5", std::ios::binary) << text; }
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

// What the Profile tab in front shows.
std::vector<guitest::DrawnItem> shownRows(guitest::App& app, const std::string& kind) {
    std::vector<guitest::DrawnItem> rows;
    for (guitest::DrawnItem& item : app.items("profileView")) {
        if (item.kind == kind) {
            rows.push_back(std::move(item));
        }
    }
    return rows;
}

std::string namesOf(const std::vector<guitest::DrawnItem>& rows) {
    std::string names;
    for (const guitest::DrawnItem& row : rows) {
        names += (names.empty() ? "" : ", ") + row.text;
    }
    return names;
}

std::string selectedTab(guitest::App& app) {
    for (const guitest::DrawnItem& item : app.items("documentTabs")) {
        if (item.kind == "tab" && item.selected) {
            return item.text;
        }
    }
    return {};
}

void picture(guitest::App& app, const std::string& view, const std::string& name) {
    const fs::path file = fs::temp_directory_path() / name;
    app.ask("{\"cmd\":\"screenshot\",\"name\":\"" + view + "\",\"path\":\"" + file.generic_string() + "\"}");
    std::printf("picture: %s\n", file.string().c_str());
}

// A label's text: the property comes as JSON.
std::string labelText(guitest::App& app, const std::string& name) {
    const std::string json = app.property(name, "text");
    std::string text;
    for (std::size_t i = 1; i + 1 < json.size(); ++i) {
        i += json[i] == '\\' ? 1 : 0;
        text += json[i];
    }
    return text;
}

profile::Checksum checksumOf(std::string text) {
    profile::Checksum checksum;
    checksum.kind = profile::Checksum::Kind::Sha256;
    checksum.bytes.resize(32);
    ::BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(text.data()), static_cast<ULONG>(text.size()), checksum.bytes.data(), 32);
    return checksum;
}

// The heat beside the text of the editor in front: "7 60%, 9 100%".
std::string heatOf(guitest::App& app) {
    std::string text;
    for (const guitest::DrawnItem& item : app.items("cppEditorText")) {
        if (item.kind == "heat") {
            text += (text.empty() ? "" : ", ") + item.detail + " " + item.text;
        }
    }
    return text;
}

bool heatBecomes(guitest::App& app, const std::string& expected) {
    const bool found = waitFor(std::chrono::seconds(10), [&]() { return heatOf(app) == expected; });
    EXPECT_EQ(heatOf(app), expected);
    return found;
}

// stored.ctprofile, with numbers that are known: burn 60 of 100 samples, other 35, away 5.
void storeProfile(const ProfileProject& project) {
    project.write("other.cpp", "int other() {\n    return 1;\n}\n");
    using profile::Profile;
    Profile stored;
    stored.about.program = "tiny.exe";
    stored.about.preset = "ninja-debug";
    stored.about.note = "a note";
    stored.sampleNs = 1000000;
    stored.modules = { "tiny.exe", "ntdll.dll" };
    stored.files = { { (project.project() / "main.cpp").string(), checksumOf(kMain) }, { (project.project() / "other.cpp").string(), {} }, { "C:\\gone\\away.cpp", {} } };
    stored.files[1].checksum.kind = profile::Checksum::Kind::Md5;
    stored.files[1].checksum.bytes.assign(16, 1);   // of another text
    stored.functions = { { 0, "main", {} }, { 0, "burn", {} }, { 0, "other", {} }, { 0, "away", {} }, { 1, "RtlUserThreadStart", {} } };
    stored.frames = { { 0, 0, 9, false }, { 1, 0, 7, false }, { 2, 1, 2, false }, { 3, 2, 5, false }, { 4, Profile::kNone, 0, false } };
    stored.nodes = { { Profile::kNone, 4 }, { 0, 0 }, { 1, 1 }, { 1, 2 }, { 3, 3 } };
    for (std::uint64_t i = 0; i < 100; ++i) {
        stored.samples.push_back({ i * 1000000, 1, i < 60 ? 2u : i < 95 ? 3u : 4u });   // burn 60, other 35, away 5
    }
    saveProfile(stored, project.project() / "stored.ctprofile");
}

// loops.ctprofile: a loop in loops.cpp with 90 of 100 samples, and 10 after it.
void storeLoops(const ProfileProject& project) {
    using profile::Profile;
    Profile stored;
    stored.about.program = "tiny.exe";
    stored.sampleNs = 1000000;
    stored.modules = { "tiny.exe" };
    stored.files = { { (project.project() / "loops.cpp").string(), {} } };
    stored.functions = { { 0, "loops", {} } };
    stored.frames = { { 0, 0, 5, false }, { 0, 0, 7, false } };
    stored.nodes = { { Profile::kNone, 0 }, { Profile::kNone, 1 } };
    std::ifstream in(project.project() / "loops.cpp", std::ios::binary);
    stored.files[0].checksum = checksumOf(std::string(std::istreambuf_iterator<char>(in), {}));
    for (std::uint64_t i = 0; i < 100; ++i) {
        stored.samples.push_back({ i * 1000000, 1, i < 90 ? 0u : 1u });
    }
    saveProfile(stored, project.project() / "loops.ctprofile");
}

// templates.ctprofile: sum<int> 60 samples and sum<double> 30, in the loop at line 4; useSum 10.
void storeTemplates(const ProfileProject& project) {
    const std::string text = "template <typename T>\nT sum(T n) {\n    T all = 0;\n    for (T i = 0; i < n; i += 1) {\n        all += i;\n    }\n    return all;\n}\n"
                             "int useSum() {\n    return sum(3) + (int)sum(4.0);\n}\n";
    project.write("templates.cpp", text);
    using profile::Profile;
    Profile stored;
    stored.about.program = "tiny.exe";
    stored.sampleNs = 1000000;
    stored.modules = { "tiny.exe" };
    stored.files = { { (project.project() / "templates.cpp").string(), checksumOf(text) } };
    stored.functions = { { 0, "sum<int>", {} }, { 0, "sum<double>", {} }, { 0, "useSum", {} } };
    stored.frames = { { 0, 0, 5, false }, { 1, 0, 5, false }, { 2, 0, 10, false } };
    stored.nodes = { { Profile::kNone, 2 }, { 0, 0 }, { 0, 1 } };
    for (std::uint64_t i = 0; i < 100; ++i) {
        stored.samples.push_back({ i * 1000000, 1, i < 60 ? 1u : i < 90 ? 2u : 0u });
    }
    saveProfile(stored, project.project() / "templates.ctprofile");
}

// A click as messages to the app's own window: the user's mouse stays where it is.
void postClick(guitest::App& app, POINT at, bool twice = false) {
    struct Search {
        DWORD pid;
        POINT at;
        HWND found;
    } search{ app.processId(), at, nullptr };
    ::EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& wanted = *reinterpret_cast<Search*>(data);
        DWORD pid = 0;
        ::GetWindowThreadProcessId(window, &pid);
        RECT box{};
        ::GetWindowRect(window, &box);
        if (pid != wanted.pid || !::IsWindowVisible(window) || !::PtInRect(&box, wanted.at)) {
            return TRUE;
        }
        wanted.found = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    if (search.found == nullptr) {
        throw std::runtime_error("no window of the app is there");
    }
    HWND window = search.found;
    POINT client = at;
    while (true) {
        client = at;
        ::ScreenToClient(window, &client);
        const HWND child = ::ChildWindowFromPointEx(window, client, CWP_SKIPINVISIBLE);
        if (child == nullptr || child == window) {
            break;
        }
        window = child;
    }
    const LPARAM where = MAKELPARAM(client.x, client.y);
    ::PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, where);
    ::PostMessageW(window, WM_LBUTTONUP, 0, where);
    if (twice) {
        ::PostMessageW(window, WM_LBUTTONDBLCLK, MK_LBUTTON, where);
        ::PostMessageW(window, WM_LBUTTONUP, 0, where);
    }
    app.waitIdle();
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
    ASSERT_TRUE(answer(app, "profilePreset"));   // Add Profiling Preset
    ASSERT_TRUE(programSays(app, "mode load")) << texts(app) << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(project.project() / "CMakeUserPresets.json"));
    ::Sleep(2000);
    app.chooseMenuItem("menuBar", "Debug", "Stop Profiling");
    ASSERT_TRUE(waitFor(kProfileTime, [&]() { return namesOf(shownRows(app, "function")).find("burn") != std::string::npos; })) << texts(app);
    EXPECT_NE(selectedTab(app).find("tiny.ctprofile"), std::string::npos) << selectedTab(app);
    EXPECT_EQ(labelText(app, "profileNote").find("optimized"), std::string::npos) << labelText(app, "profileNote");
    picture(app, "profileRoot", "profile_tab_recorded.bmp");
    EXPECT_FALSE(::DeleteFileW(project.exe("ninja-debug-profile").c_str())) << "it goes on running";
    ASSERT_EQ(project.kept(".ctprofile").size(), 1u);
    ASSERT_EQ(project.kept(".diagsession").size(), 1u);
    EXPECT_TRUE(project.kept("").empty()) << "the work folder is gone";

    // The raw recording says the same: for each function its share, its total and its samples.
    const std::string raw = run({ (fs::path(CODETOOLS_EXE).parent_path() / "codetools_profile.exe").string(), "report", project.kept(".diagsession").front().string(),
                                  "--top", "0", "--hide-system" });
    const std::vector<guitest::DrawnItem> shown = shownRows(app, "function");
    EXPECT_GE(shown.size(), 1u);
    std::size_t from = 0;
    for (const guitest::DrawnItem& row : shown) {   // in the same order
        std::istringstream numbers(row.detail);
        std::string own, total, samples;
        numbers >> own >> total >> samples;
        from = raw.find("!" + row.text, from);
        ASSERT_NE(from, std::string::npos) << row.text << "\n" << raw;
        std::istringstream line(raw.substr(raw.rfind('\n', from) + 1));
        std::string rawOwn, rawTotal, rawSamples;
        line >> rawOwn >> rawTotal >> rawSamples;
        EXPECT_EQ(own + " " + total + " " + samples, rawOwn + " " + rawTotal + " " + rawSamples) << row.text;
    }
    app.key(VK_F5, false, true);   // Shift+F5
    ASSERT_TRUE(programSays(app, "tiny.exe stopped", std::chrono::seconds(10))) << texts(app);

    // With its key, ended with Shift+F5: that makes the profile too. The new preset is the selected one, so nothing is asked.
    const std::string first = selectedTab(app);
    app.key(VK_F2, false, false, true);   // Alt+F2
    ASSERT_TRUE(waitFor(kBuildTime, [&]() {
        const std::string text = app.textOf("programText");
        return text.find("mode load") != std::string::npos && text.find("stopped") == std::string::npos;
    })) << texts(app);
    ::Sleep(1000);
    app.key(VK_F5, false, true);
    ASSERT_TRUE(waitFor(kProfileTime, [&]() { return selectedTab(app) != first; })) << texts(app);
    EXPECT_EQ(project.kept(".ctprofile").size(), 2u);

    // The first one again, from the list of those that are kept.
    app.chooseMenuItem("menuBar", "Debug", "Open Profile...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.items("quickPickList").size() == 2; }));
    app.key(VK_DOWN);
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == first; })) << selectedTab(app) << ", not " << first << ", focus " << app.ask("{\"cmd\":\"focused\"}").raw();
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
        return selectedTab(app).find("tiny.ctprofile") != std::string::npos || app.textOf("programText").find("== not profiled: ") != std::string::npos;
    })) << texts(app);
    const std::size_t before = project.kept(".ctprofile").size();
    if (before != 0) {
        EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "profileNote").find("isn't optimized") != std::string::npos; }));
    }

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

// Nothing is recorded: the numbers are known.
TEST(CodetoolsProfileTabGui, AStoredProfileIsSortedSearchedAndGoesToTheSource) {
    ProfileProject project;
    storeProfile(project);
    project.write("damaged.ctprofile", "hello");

    guitest::App app(CODETOOLS_EXE, project.arguments());
    const auto names = [&](const char* kind) { return namesOf(shownRows(app, kind)); };
    const auto becomes = [&](const char* kind, const std::string& expected) {
        const bool found = waitFor(std::chrono::seconds(10), [&]() { return names(kind) == expected; });
        EXPECT_EQ(names(kind), expected) << kind;
        return found;
    };
    const auto rowOf = [&](const char* kind, const std::string& name) {
        for (const guitest::DrawnItem& row : shownRows(app, kind)) {
            if (row.text == name) {
                return row;
            }
        }
        throw std::runtime_error("no row " + name);
    };
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.resizeWindow(1600, 1000); return true; })) << "no window";   // room for all of the tab
    app.waitIdle();
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "stored.ctprofile"); return true; }));
    app.doubleClickRow("explorerTree", "stored.ctprofile");
    ASSERT_TRUE(becomes("function", "burn, other, away, main"));
    EXPECT_EQ(rowOf("function", "burn").detail, "60.0% 60.0% 60 main.cpp:7");
    EXPECT_TRUE(rowOf("function", "burn").selected);
    EXPECT_TRUE(rowOf("function", "away").muted) << "5 samples";
    EXPECT_NE(labelText(app, "profileSummary").find("100 samples"), std::string::npos) << labelText(app, "profileSummary");
    EXPECT_EQ(labelText(app, "profileNote"), "Note: a note");
    EXPECT_EQ(names("caller"), "main");
    app.findRow("profileTree", "60.0%  burn  (60)");
    picture(app, "profileRoot", "profile_tab.bmp");

    // Its callers and what they call; then the tree.
    app.clickSegment("profileCallersAs", 1);   // Lists
    app.clickAt(rowOf("caller", "main").center());
    ASSERT_TRUE(becomes("callee", "burn, other"));
    EXPECT_EQ(labelText(app, "profilePicked"), "main");
    app.clickAt(rowOf("callee", "other").center());
    ASSERT_TRUE(becomes("callee", "away"));
    app.clickRow("profileTree", "main");
    ASSERT_TRUE(becomes("callee", "burn, other"));

    // Sorted and searched; with the system's code.
    app.click("profileByTotal");
    becomes("function", "main, burn, other, away");
    app.click("profileByName");
    becomes("function", "away, burn, main, other");
    app.click("profileByOwn");
    app.click("profileSearch");
    app.type(L"MAIN.cpp");
    becomes("function", "burn, main");
    for (int i = 0; i < 8; ++i) {
        app.key(VK_BACK);
    }
    app.click("profileHideSystem");
    becomes("function", "burn, other, away, RtlUserThreadStart, main");
    app.click("profileHideSystem");
    ASSERT_TRUE(becomes("function", "burn, other, away, main"));

    // To the source, by a double-click and by Enter.
    app.doubleClickAt(rowOf("function", "burn").center());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "main.cpp"; })) << selectedTab(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.caret("cppEditorText").number("line") == 7; })) << app.caret("cppEditorText").raw();
    app.doubleClickRow("explorerTree", "stored.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "stored.ctprofile"; }));
    app.clickAt(rowOf("function", "other").center());
    const std::string before = "picked " + labelText(app, "profilePicked") + ", focus " + app.ask("{\"cmd\":\"focused\"}").raw();
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "other.cpp"; }))
        << selectedTab(app) << "; before Enter: " << before << "; now: picked " << labelText(app, "profilePicked") << ", focus "
        << app.ask("{\"cmd\":\"focused\"}").raw() << ", status " << labelText(app, "statusMessage");
    EXPECT_NE(labelText(app, "statusMessage").find("other.cpp has changed since the recording"), std::string::npos) << labelText(app, "statusMessage");
    app.doubleClickRow("explorerTree", "stored.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "stored.ctprofile"; }));
    app.doubleClickAt(rowOf("function", "away").center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "statusMessage").find("isn't on this computer") != std::string::npos; }))
        << labelText(app, "statusMessage");

    // A file that isn't one, in the tab's place.
    app.key(L'W', true);   // Ctrl+W closes the tab
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) != "stored.ctprofile"; }));
    app.doubleClickRow("explorerTree", "damaged.ctprofile");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "profileMessage").find("This profile can't be opened: ") == 0; }));
    EXPECT_FALSE(app.find("profileBody").visible);
    ASSERT_TRUE(app.closeWindow());
}

// The pictures: a part of the time dragged on the timeline is what every view shows, and the flame graph zooms.
TEST(CodetoolsProfileTabGui, ADraggedTimeRangeIsFollowedByEveryView) {
    ProfileProject project;
    storeProfile(project);   // burn until 60 ms, other until 95 ms, then away
    guitest::App app(CODETOOLS_EXE, project.arguments());
    const auto itemsOf = [&](const char* view, const char* kind) {
        std::vector<guitest::DrawnItem> found;
        for (guitest::DrawnItem& item : app.items(view)) {
            if (item.kind == kind) {
                found.push_back(std::move(item));
            }
        }
        return found;
    };
    const auto itemOf = [&](const char* view, const char* kind, const std::string& text) {
        for (const guitest::DrawnItem& item : itemsOf(view, kind)) {
            if (item.text == text) {
                return item;
            }
        }
        throw std::runtime_error("no " + text + " in " + view);
    };
    const auto becomes = [&](const std::function<std::string()>& what, const std::string& expected) {
        const bool found = waitFor(std::chrono::seconds(10), [&]() { return what() == expected; });
        EXPECT_EQ(what(), expected);
        return found;
    };
    const auto functions = [&]() { return namesOf(shownRows(app, "function")); };
    const auto boxes = [&]() { return namesOf(itemsOf("profileFlame", "box")); };
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.resizeWindow(1600, 1000); return true; })) << "no window";   // room for all of the tab
    app.waitIdle();
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "stored.ctprofile"); return true; }));
    app.doubleClickRow("explorerTree", "stored.ctprofile");
    ASSERT_TRUE(becomes(functions, "burn, other, away, main"));
    app.clickSegment("profileCallsAs", 1);   // Flame Graph
    ASSERT_TRUE(becomes(boxes, "main, burn, other, away"));
    EXPECT_FALSE(app.find("profileTreeScroll").visible);
    EXPECT_FALSE(app.find("profileAllTime").visible);
    picture(app, "profileRoot", "profile_flame.bmp");

    // From 70% to the end: only other, and away.
    const std::vector<guitest::DrawnItem> lanes = itemsOf("profileTimeline", "lane");
    ASSERT_EQ(lanes.size(), 1u);
    const POINT middle = lanes[0].center();
    const LONG half = static_cast<LONG>(lanes[0].w / 2);
    app.drag(POINT{ middle.x + half * 4 / 10, middle.y }, POINT{ middle.x + half + 20, middle.y });
    ASSERT_TRUE(becomes(functions, "other, away, main"));
    ASSERT_TRUE(becomes(boxes, "main, other, away"));
    EXPECT_NE(labelText(app, "profileSummary").find(" of 100 samples"), std::string::npos) << labelText(app, "profileSummary");
    EXPECT_EQ(labelText(app, "profileTimeRange").find("Only "), 0u) << labelText(app, "profileTimeRange");
    EXPECT_EQ(labelText(app, "profilePicked"), "other") << "burn has no time there";
    EXPECT_EQ(namesOf(itemsOf("profileBands", "callee")), "away, its own code");
    EXPECT_EQ(namesOf(itemsOf("profileBands", "caller")), "main");
    EXPECT_NE(app.tree("profileTree").rowTexts().front().find("100.0%  main"), std::string::npos);
    EXPECT_EQ(app.tree("profileTree").rowTexts().size(), 3u);
    picture(app, "profileRoot", "profile_range.bmp");
    app.key(VK_ESCAPE);
    ASSERT_TRUE(becomes(functions, "burn, other, away, main"));
    app.drag(POINT{ middle.x - half + 5, middle.y }, POINT{ middle.x - half / 2, middle.y });
    ASSERT_TRUE(becomes(functions, "burn, main"));
    app.click("profileAllTime");
    ASSERT_TRUE(becomes(functions, "burn, other, away, main"));

    // Zoomed by a click, and by keys.
    app.clickAt(itemOf("profileFlame", "box", "other").center());
    ASSERT_TRUE(becomes(boxes, "main, other, away"));
    EXPECT_EQ(labelText(app, "profilePicked"), "other");
    app.key(VK_DOWN);
    EXPECT_TRUE(becomes([&]() { return labelText(app, "profilePicked"); }, "away"));
    app.key(VK_UP);
    app.key(VK_BACK);
    ASSERT_TRUE(becomes(boxes, "main, burn, other, away"));
    app.key(VK_LEFT);
    EXPECT_TRUE(becomes([&]() { return labelText(app, "profilePicked"); }, "burn"));
    app.clickAt(itemOf("profileBands", "caller", "main").center());
    EXPECT_TRUE(becomes([&]() { return labelText(app, "profilePicked"); }, "main"));

    // Its tooltip comes when the pointer rests, stays while it does, and goes with the tab though the pointer never leaves.
    app.hoverAt(itemOf("profileFlame", "box", "burn").center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText().rfind("burn\n60.0%, 60 samples\n", 0) == 0; })) << app.tooltipText();
    ::Sleep(1000);
    EXPECT_NE(app.tooltipText(), "");
    app.key('P', true);   // Go to File, all by keyboard
    app.type(L"main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.items("quickPickList").size() == 1; }));
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "main.cpp"; })) << selectedTab(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(3), [&]() { return app.tooltipText().empty(); })) << app.tooltipText();
    app.key('W', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "stored.ctprofile"; })) << selectedTab(app);

    app.doubleClickAt(itemOf("profileFlame", "box", "burn").center());
    EXPECT_TRUE(becomes([&]() { return selectedTab(app); }, "main.cpp"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.caret("cppEditorText").number("line") == 7; })) << app.caret("cppEditorText").raw();
    ASSERT_TRUE(app.closeWindow());
}

// Heat beside the lines, as the user types, hovers, and turns it off.
TEST(CodetoolsProfileTabGui, HeatStaysOnItsLinesWhileTyping) {
    ProfileProject project;
    storeProfile(project);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.resizeWindow(1600, 1000); return true; })) << "no window";
    app.waitIdle();
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "stored.ctprofile"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "main.cpp"; }));
    EXPECT_EQ(heatOf(app), "") << "no profile is open";
    app.doubleClickRow("explorerTree", "stored.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "stored.ctprofile" && !shownRows(app, "function").empty(); }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(heatBecomes(app, "7 60%, 9 100%"));
    picture(app, "cppEditorText", "profile_heat.bmp");

    // What the strip says.
    for (const guitest::DrawnItem& item : app.items("cppEditorText")) {
        if (item.kind == "heat" && item.detail == "7") {
            app.hoverAt(item.center());
        }
    }
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText().find("60.0% of the CPU time (60 samples)") == 0; })) << app.tooltipText();

    // A line above; then one that is hot, until that is undone.
    app.clickAt(app.textPoint("cppEditorText", 0));
    app.key(VK_HOME, true);
    app.type(L"// new");
    app.key(VK_RETURN);   // type() can't: a typed \n isn't Enter
    EXPECT_EQ(app.caret("cppEditorText").number("line"), 2) << app.caret("cppEditorText").raw();
    ASSERT_TRUE(heatBecomes(app, "8 60%, 10 100%"));
    const std::string text = std::string("// new\n") + kMain;
    app.clickAt(app.textPoint("cppEditorText", text.find("    for (int i")));
    app.key(VK_END);
    app.type(L" ");
    ASSERT_TRUE(heatBecomes(app, "10 100%"));
    app.key(VK_BACK);
    ASSERT_TRUE(heatBecomes(app, "8 60%, 10 100%"));

    // Off and on, in the menu.
    app.chooseMenuItem("menuBar", "Debug", "Heat in Editors");
    ASSERT_TRUE(heatBecomes(app, ""));
    app.chooseMenuItem("menuBar", "Debug", "Heat in Editors");
    ASSERT_TRUE(heatBecomes(app, "8 60%, 10 100%"));

    // Only a part of the time.
    app.doubleClickRow("explorerTree", "stored.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "stored.ctprofile"; }));
    std::vector<guitest::DrawnItem> lanes;
    for (const guitest::DrawnItem& item : app.items("profileTimeline")) {
        if (item.kind == "lane") {
            lanes.push_back(item);
        }
    }
    ASSERT_EQ(lanes.size(), 1u);
    const POINT middle = lanes[0].center();
    const LONG half = static_cast<LONG>(lanes[0].w / 2);
    app.drag(POINT{ middle.x + half * 4 / 10, middle.y }, POINT{ middle.x + half + 20, middle.y });
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(heatBecomes(app, "10 100%")) << "burn has no time there";
    app.requestClose();   // main.cpp isn't saved, and the test's folder goes
}

// The same without mouse or keyboard, as far as that goes.
TEST(CodetoolsProfileMcp, HeatIsBesideTheCodeAndFollowsIt) {
    ProfileProject project;
    storeProfile(project);
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-heat-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    const auto path = [&](const char* name) { return (project.project() / name).generic_string(); };
    const auto open = [&](const char* name) { return client.call("open_document", "{\"path\":\"" + path(name) + "\"}"); };
    const auto insert = [&](const char* name, int line, const std::string& text) {
        return client.call("edit_document", "{\"path\":\"" + path(name) + "\",\"line\":" + std::to_string(line) + ",\"column\":1,\"endLine\":" +
                                            std::to_string(line) + ",\"endColumn\":1,\"newText\":\"" + text + "\"}");
    };
    open("stored.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return !shownRows(app, "function").empty(); }));
    open("main.cpp");
    ASSERT_TRUE(heatBecomes(app, "7 60%, 9 100%"));
    picture(app, "cppEditorText", "profile_heat.bmp");
    insert("main.cpp", 1, "// one\\n// two\\n");
    ASSERT_TRUE(heatBecomes(app, "9 60%, 11 100%"));
    insert("main.cpp", 9, "/* hot */");
    ASSERT_TRUE(heatBecomes(app, "11 100%")) << "a changed line has none";

    // One whose compiled text is gone says so.
    open("other.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("profileNotice").visible; }));
    EXPECT_EQ(heatOf(app), "");
    picture(app, "cppEditorText", "profile_heat_lost.bmp");

    // The setting, and the tab that goes.
    open("main.cpp");
    project.writeSettings("{ performance: { heatInEditors: false } }");
    ASSERT_TRUE(heatBecomes(app, ""));
    project.writeSettings("{ }");
    ASSERT_TRUE(heatBecomes(app, "11 100%"));

    // Another profile, opened later, counts until its tab closes. It has a loop of three lines.
    project.write("loops.cpp", "int work(int);\nint loops() {\n    int sum = 0;\n    for (int i = 0; i < 9; ++i) {\n        sum += work(i);\n    }\n    return sum;\n}\n");
    storeLoops(project);
    open("loops.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return selectedTab(app) == "loops.ctprofile" && !shownRows(app, "function").empty(); }));
    open("main.cpp");
    ASSERT_TRUE(heatBecomes(app, "")) << "the other profile knows nothing of it";
    open("loops.cpp");
    ASSERT_TRUE(heatBecomes(app, "4-6 90%, 5 90%, 7 10%"));
    picture(app, "cppEditorText", "profile_heat_loop.bmp");
    ASSERT_TRUE(app.ask("{\"cmd\":\"darkMode\",\"mode\":\"light\"}").ok());
    app.waitIdle();
    ::Sleep(700);   // the posted restyle, and a frame drawn after it
    picture(app, "cppEditorText", "profile_heat_light.bmp");
    client.call("close_document", "{\"path\":\"" + path("loops.ctprofile") + "\"}");
    ASSERT_TRUE(heatBecomes(app, ""));
    open("main.cpp");
    ASSERT_TRUE(heatBecomes(app, "11 100%"));
}

// A template's row and its loop, the text under the pointer, and lines that have moved.
TEST(CodetoolsProfileTabGui, TemplatesLoopsAndTheHover) {
    ProfileProject project;
    storeTemplates(project);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    const auto names = [&](const char* kind) { return namesOf(shownRows(app, kind)); };
    const auto becomes = [&](const char* kind, const std::string& expected) {
        const bool found = waitFor(std::chrono::seconds(20), [&]() { return names(kind) == expected; });
        EXPECT_EQ(names(kind), expected) << kind;
        return found;
    };
    const auto line = [&]() { return app.caret("cppEditorText").number("line"); };
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.resizeWindow(1600, 1000); return true; })) << "no window";
    app.waitIdle();
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "templates.ctprofile"); return true; }));
    app.doubleClickRow("explorerTree", "templates.ctprofile");
    ASSERT_TRUE(becomes("function", "sum<...> (2 instances), useSum")) << "once the folder is indexed";
    ASSERT_TRUE(becomes("loop", "for (T i = 0; i < n; i += 1) {"));

    // Opened by its arrow and closed by a key.
    const guitest::DrawnItem all = shownRows(app, "function").at(0);
    EXPECT_TRUE(all.folded);
    const double scale = app.windowDpi() / 96.0;
    app.clickAt(POINT{ static_cast<LONG>(all.x + (62 + 62 + 72 + 10) * scale), all.center().y });
    ASSERT_TRUE(becomes("function", "sum<...> (2 instances), sum<int>, sum<double>, useSum"));
    picture(app, "profileRoot", "profile_templates.bmp");
    app.clickAt(shownRows(app, "function").at(2).center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return labelText(app, "profilePicked") == "sum<double>"; })) << labelText(app, "profilePicked");
    ASSERT_TRUE(becomes("loop", "for (T i = 0; i < n; i += 1) {"));
    app.clickAt(shownRows(app, "function").at(0).center());
    app.key(VK_LEFT);
    ASSERT_TRUE(becomes("function", "sum<...> (2 instances), useSum"));

    // To the loop, and then to where the lines are after an edit that isn't saved.
    ASSERT_TRUE(becomes("loop", "for (T i = 0; i < n; i += 1) {"));
    app.clickAt(shownRows(app, "loop").at(0).center());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "templates.cpp"; }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return line() == 4; })) << line();
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.key(VK_RETURN);
    app.key(VK_RETURN);
    app.doubleClickRow("explorerTree", "templates.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "templates.ctprofile"; }));
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownRows(app, "loop").size() == 1 && shownRows(app, "loop")[0].detail == "90.0% lines 6-8"; }));
    app.doubleClickAt(shownRows(app, "function").at(1).center());   // useSum, compiled at line 10
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "templates.cpp *"; })) << selectedTab(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return line() == 12; })) << line();

    // On a use of an instance: what the template cost.
    const std::string text = "\n\ntemplate <typename T>\nT sum(T n) {\n    T all = 0;\n    for (T i = 0; i < n; i += 1) {\n        all += i;\n    }\n    return all;\n}\n"
                             "int useSum() {\n    return sum(3) + (int)sum(4.0);\n}\n";
    app.hoverText("cppEditorText", text.find("sum(3)"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.tooltipText().find("90.0% of the last profile, called from useSum") != std::string::npos; }))
        << app.tooltipText();
    app.requestClose();
}

// Without mouse or keyboard: the tab opens and says what is in the file.
// Claude has just opened the hot loop's source and is still answering, and the user resizes the window.
TEST(CodetoolsProfileTabGui, TheWindowIsResizedWhileClaudeAnswers) {
    ProfileProject project;
    std::string source = "int all = 0;\nvoid loops() {\n    for (int i = 0; i < 10; ++i) {\n        // hot\n        all += i;\n    }\n    all = 0;\n}\n";
    for (int i = 0; i < 700; ++i) {
        source += "int other" + std::to_string(i) + "(int n) {\n    return n + " + std::to_string(i) + ";\n}\n\n";
    }
    project.write("loops.cpp", source);
    storeLoops(project);
    project.write("../account_reply.json", R"({"limits": []})");   // not the real account's
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-resize-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    const fs::path state = project.project().parent_path();
    arguments.insert(arguments.end(), { "--claude-sidecar", FAKE_SIDECAR_EXE, "--claude-scenario", "streams", "--claude-account-reply", (state / "account_reply.json").string(),
                                        "--claude-tool-log", (state / "toollog").string() });
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    const auto open = [&](const char* name) { client.call("open_document", "{\"path\":\"" + (project.project() / name).generic_string() + "\"}"); };
    app.resizeWindow(1500, 950);
    open("loops.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app) == "loops.ctprofile"; }));
    app.chooseMenuItem("menuBar", "Claude", "Open Panel");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("claudeInput").visible; }));
    app.click("claudeInput");
    app.type(L"why is this slow?");
    app.key(VK_RETURN);
    const auto said = [&]() { return app.textOf("claudeConversation"); };
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return said().find("The hot loop") != std::string::npos; })) << said() << texts(app);
    EXPECT_EQ(selectedTab(app), "loops.cpp");

    const std::size_t before = said().size();
    bool inTheMiddle = true;
    for (const POINT by : { POINT{ -500, -300 }, POINT{ 450, 250 }, POINT{ -800, -500 }, POINT{ 800, 500 } }) {
        app.dragCornerBy(by.x, by.y);
        ASSERT_TRUE(app.running()) << "it ended with " << std::hex << app.exitCode();
        inTheMiddle = inTheMiddle && said().find("Stream over.") == std::string::npos;
        open(by.x < 0 ? "loops.ctprofile" : "loops.cpp");
        ASSERT_TRUE(app.running()) << "it ended with " << std::hex << app.exitCode();
    }
    EXPECT_TRUE(inTheMiddle) << "the answer was over before the last drag";
    EXPECT_GT(said().size(), before);
    EXPECT_TRUE(waitFor(std::chrono::seconds(40), [&]() { return said().find("Stream over.") != std::string::npos; })) << said();
    const RECT last = app.windowRect();
    EXPECT_GT(last.right - last.left, 1000) << "the corner was dragged back";

    ASSERT_TRUE(app.closeWindow());
    EXPECT_EQ(app.exitCode(), 0u);
    EXPECT_FALSE(project.kept(".json5").empty()) << "the folder's state is saved";
}

TEST(CodetoolsProfileMcp, TemplatesAreOneRowAndLoopsAreListed) {
    ProfileProject project;
    storeTemplates(project);
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-templates-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    client.call("open_document", "{\"path\":\"" + (project.project() / "templates.ctprofile").generic_string() + "\"}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return namesOf(shownRows(app, "function")) == "sum<...> (2 instances), useSum"; }))
        << namesOf(shownRows(app, "function"));
    EXPECT_EQ(shownRows(app, "function").at(0).detail, "90.0% 90.0% 90 templates.cpp:5");
    EXPECT_NE(app.property("profilePicked", "text").find("The hottest of sum<...> (2 instances)"), std::string::npos) << app.property("profilePicked", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownRows(app, "loop").size() == 1; }));
    const std::vector<guitest::DrawnItem> loops = shownRows(app, "loop");
    ASSERT_EQ(loops.size(), 1u);
    EXPECT_EQ(loops[0].text, "for (T i = 0; i < n; i += 1) {");
    EXPECT_EQ(loops[0].detail, "90.0% lines 4-6");
    picture(app, "profileRoot", "profile_templates.bmp");
    // Edited and not saved: the index reads the editor's text, and the loop is where it is there.
    client.call("open_document", "{\"path\":\"" + (project.project() / "templates.cpp").generic_string() + "\"}");
    client.call("edit_document", "{\"path\":\"" + (project.project() / "templates.cpp").generic_string() +
                                     "\",\"line\":1,\"column\":1,\"endLine\":1,\"endColumn\":1,\"newText\":\"\\n\\n\\n\\n\\n\"}");
    ::Sleep(5000);   // longer than it takes to index the text and look at the index again
    client.call("open_document", "{\"path\":\"" + (project.project() / "templates.ctprofile").generic_string() + "\"}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownRows(app, "loop").size() == 1 && shownRows(app, "loop")[0].detail == "90.0% lines 9-11"; }));
    EXPECT_EQ(namesOf(shownRows(app, "function")), "sum<...> (2 instances), useSum");
    postClick(app, shownRows(app, "function").at(1).center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "profilePicked") == "useSum"; })) << labelText(app, "profilePicked");
    ::Sleep(1000);
    EXPECT_EQ(namesOf(shownRows(app, "loop")), "") << "it is not taken for the function that is now at its old lines";
    client.call("close_document", "{\"path\":\"" + (project.project() / "templates.cpp").generic_string() + "\",\"discard\":true}");
    postClick(app, shownRows(app, "function").at(0).center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownRows(app, "loop").size() == 1 && shownRows(app, "loop")[0].detail == "90.0% lines 4-6"; }));
    // Changed on disk, where the compiled text was all there is of it: its lines can't be told any more.
    std::ifstream in(project.project() / "templates.cpp", std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    in.close();
    project.write("templates.cpp", "// one\n" + text);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownRows(app, "loop").empty(); }));
    ASSERT_TRUE(app.closeWindow());
}

// The code map's boxes of one kind, as "name detail", by where they are.
std::string mapOf(guitest::App& app, const std::string& kind) {
    std::string text;
    for (const guitest::DrawnItem& box : app.items("profileMap")) {
        text += box.kind == kind ? (text.empty() ? "" : ", ") + box.text + (box.selected ? "*" : "") + " " + box.detail : "";
    }
    return text;
}

guitest::DrawnItem mapBox(guitest::App& app, const std::string& name) {
    for (const guitest::DrawnItem& box : app.items("profileMap")) {
        if (box.text == name) {
            return box;
        }
    }
    throw std::runtime_error("the code map has no box " + name);
}

POINT titleOf(const guitest::DrawnItem& folder) {
    return POINT{ static_cast<LONG>(folder.x) + 12, static_cast<LONG>(folder.y) + 8 };
}

// A profile of two files in the project, which has two more that it doesn't name.
void storeMap(const ProfileProject& project) {
    const auto lines = [](std::size_t count, const std::string& name) {
        std::string text = "int " + name + "() {\n";
        for (std::size_t i = 3; i < count; ++i) {
            text += "    // line\n";
        }
        return text + "    return 1;\n}\n";
    };
    fs::create_directories(project.project() / "draw" / "text");
    const std::string hot = lines(40, "hot");
    const std::string warm = lines(100, "warm");
    project.write("draw/text/hot.cpp", hot);
    project.write("draw/warm.cpp", warm);
    project.write("draw/cold.cpp", lines(200, "cold"));
    using profile::Profile;
    Profile stored;
    stored.about.program = "tiny.exe";
    stored.sampleNs = 1000000;
    stored.modules = { "tiny.exe" };
    stored.files = { { (project.project() / "draw" / "text" / "hot.cpp").string(), checksumOf(hot) }, { (project.project() / "draw" / "warm.cpp").string(), checksumOf(warm) } };
    stored.functions = { { 0, "hot", {} }, { 0, "warm", {} }, { 0, "unknown", {} } };
    stored.frames = { { 0, 0, 39, false }, { 1, 1, 99, false }, { 1, 1, 50, false }, { 2, Profile::kNone, 0, false } };
    stored.nodes = { { Profile::kNone, 1 }, { 0, 0 }, { Profile::kNone, 2 }, { Profile::kNone, 3 } };
    for (std::uint64_t i = 0; i < 200; ++i) {
        stored.samples.push_back({ i * 1000000, 1, i < 120 ? 1u : i < 124 ? 0u : i < 190 ? 2u : 3u });
    }
    saveProfile(stored, project.project() / "map.ctprofile");
}

TEST(CodetoolsProfileMcp, TheCodeMapZoomsFiltersAndOpens) {
    ProfileProject project;
    storeMap(project);
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-map-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    client.call("open_document", "{\"path\":\"" + (project.project() / "map.ctprofile").generic_string() + "\"}");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return shownRows(app, "function").size() >= 2; }));
    app.resizeWindow(1500, 1000);
    app.waitIdle();
    const auto segment = [&](const char* control, std::size_t index, std::size_t count) {
        const guitest::ScreenRect view = app.find(control);
        postClick(app, POINT{ static_cast<LONG>(view.x + view.w * (index + 0.5) / count), static_cast<LONG>(view.y + view.h / 2) });
    };
    const auto becomes = [&](const std::string& kind, const std::string& expected) {
        const bool is = waitFor(std::chrono::seconds(20), [&]() { return mapOf(app, kind) == expected; });
        EXPECT_TRUE(is) << kind << ": " << mapOf(app, kind);
        return is;
    };
    segment("profileCallsAs", 2, 3);
    // By lines: cold files too, the largest first.
    const std::string program = kMain;
    ASSERT_TRUE(becomes("file", "cold.cpp 0.0% 200 lines, warm.cpp 35.0% 100 lines, hot.cpp 60.0% 40 lines, main.cpp 0.0% " +
                                    std::to_string(std::count(program.begin(), program.end(), '\n')) + " lines"));
    picture(app, "profileRoot", "profile_map.bmp");

    // A file: only its functions.
    const guitest::DrawnItem warmBefore = mapBox(app, "warm.cpp");
    postClick(app, warmBefore.center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return namesOf(shownRows(app, "function")) == "warm"; })) << namesOf(shownRows(app, "function"));
    EXPECT_EQ(labelText(app, "profileOnlyFile"), "Only functions of warm.cpp");
    EXPECT_TRUE(mapBox(app, "warm.cpp").selected);
    picture(app, "profileRoot", "profile_map_file.bmp");
    postClick(app, mapBox(app, "cold.cpp").center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return labelText(app, "profileOnlyFile") == "No functions found in cold.cpp"; }));
    segment("profileAllFiles", 0, 1);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownRows(app, "function").size() >= 2; }));

    // Into a folder, and up by its title.
    postClick(app, titleOf(mapBox(app, "text")));
    EXPECT_TRUE(becomes("file", "hot.cpp 60.0% 40 lines"));
    postClick(app, titleOf(app.items("profileMap").at(0)));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return mapOf(app, "file").rfind("cold.cpp 0.0% 200 lines, warm.cpp 35.0% 100 lines, hot.cpp 60.0% 40 lines", 0) == 0; })) << mapOf(app, "file");

    // By time, and by lines again at the same places.
    postClick(app, titleOf(app.items("profileMap").at(0)));
    segment("profileMapSize", 1, 2);
    EXPECT_TRUE(becomes("file", "hot.cpp 60.0% 40 lines, warm.cpp 35.0% 100 lines"));
    picture(app, "profileRoot", "profile_map_time.bmp");
    segment("profileMapSize", 0, 2);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return mapOf(app, "file").rfind("cold.cpp", 0) == 0; }));
    EXPECT_EQ(mapBox(app, "warm.cpp").x, warmBefore.x);
    EXPECT_EQ(app.items("profileMapLegend").at(0).text, "5.0% has no source file");

    // At its hottest line, where that is now; a file without samples at the start.
    client.call("open_document", "{\"path\":\"" + (project.project() / "draw" / "warm.cpp").generic_string() + "\"}");
    client.call("edit_document", "{\"path\":\"" + (project.project() / "draw" / "warm.cpp").generic_string() +
                                     "\",\"line\":1,\"column\":1,\"endLine\":1,\"endColumn\":1,\"newText\":\"\\n\\n\\n\"}");
    client.call("open_document", "{\"path\":\"" + (project.project() / "map.ctprofile").generic_string() + "\"}");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "map.ctprofile"; }));
    postClick(app, mapBox(app, "warm.cpp").center(), true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "warm.cpp *"; })) << selectedTab(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.caret("cppEditorText").number("line") == 53; })) << app.caret("cppEditorText").number("line");
    client.call("open_document", "{\"path\":\"" + (project.project() / "map.ctprofile").generic_string() + "\"}");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "map.ctprofile"; }));
    postClick(app, mapBox(app, "cold.cpp").center(), true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "cold.cpp"; })) << selectedTab(app);
    client.call("close_document", "{\"path\":\"" + (project.project() / "draw" / "warm.cpp").generic_string() + "\",\"discard\":true}");
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsProfileTabGui, TheCodeMapByMouseAndKeys) {
    ProfileProject project;
    storeMap(project);
    guitest::App app(CODETOOLS_EXE, project.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("explorerTree").visible; }));
    app.resizeWindow(1500, 1000);
    app.waitIdle();
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "map.ctprofile"); return true; }));
    app.doubleClickRow("explorerTree", "map.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return shownRows(app, "function").size() >= 2; }));
    app.clickSegment("profileCallsAs", 2);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return mapOf(app, "file").rfind("cold.cpp 0.0% 200 lines, warm.cpp 35.0% 100 lines, hot.cpp 60.0% 40 lines", 0) == 0; }))
        << mapOf(app, "file");
    const auto onlyIn = [&](const std::string& name) {
        return waitFor(std::chrono::seconds(5), [&]() { return labelText(app, "profileOnlyFile").find(" " + name) != std::string::npos && mapBox(app, name).selected; });
    };

    // What a box says when the pointer rests on it.
    app.hoverAt(mapBox(app, "warm.cpp").center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText().find("35.0% in its own code (70 samples), 95.0% with what it calls\n100 lines") != std::string::npos; }))
        << app.tooltipText();

    // A click, and from there by keys: to the left, back, and down into the other folder.
    app.clickAt(mapBox(app, "warm.cpp").center());
    EXPECT_TRUE(onlyIn("warm.cpp"));
    EXPECT_EQ(namesOf(shownRows(app, "function")), "warm");
    app.key(VK_LEFT);
    EXPECT_TRUE(onlyIn("cold.cpp"));
    app.key(VK_RIGHT);
    EXPECT_TRUE(onlyIn("warm.cpp"));
    app.key(VK_DOWN);
    EXPECT_TRUE(onlyIn("hot.cpp"));
    app.key(VK_SPACE);   // the folder it is in
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return mapOf(app, "file") == "hot.cpp* 60.0% 40 lines"; })) << mapOf(app, "file");
    app.key(VK_BACK);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return mapOf(app, "file").rfind("cold.cpp", 0) == 0; })) << mapOf(app, "file");

    // Another part of the time: other numbers, the same places.
    const guitest::DrawnItem before = mapBox(app, "warm.cpp");
    const guitest::ScreenRect lanes = app.find("profileTimeline");
    app.drag(POINT{ static_cast<LONG>(lanes.x + lanes.w - 5), static_cast<LONG>(lanes.y + 10) }, POINT{ static_cast<LONG>(lanes.x + lanes.w * 0.8), static_cast<LONG>(lanes.y + 10) });
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return mapBox(app, "hot.cpp").detail == "0.0% 40 lines"; })) << mapBox(app, "hot.cpp").detail;
    EXPECT_EQ(mapBox(app, "warm.cpp").x, before.x);
    EXPECT_EQ(mapBox(app, "warm.cpp").w, before.w);
    app.click("profileAllTime");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return mapBox(app, "hot.cpp").detail == "60.0% 40 lines"; }));
    app.click("profileAllFiles");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return shownRows(app, "function").size() >= 2; }));

    app.clickAt(mapBox(app, "hot.cpp").center());
    EXPECT_TRUE(onlyIn("hot.cpp"));
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(app) == "hot.cpp"; })) << selectedTab(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.caret("cppEditorText").number("line") == 39; })) << app.caret("cppEditorText").number("line");
    ASSERT_TRUE(app.closeWindow());
}

// What Claude reads: the kept profiles, and where the time went in one, without a tab for it.
TEST(CodetoolsProfileMcp, ClaudeReadsWhereTheTimeWent) {
    ProfileProject project;
    project.write("loops.cpp", "int work(int);\nint loops() {\n    int sum = 0;\n    for (int i = 0; i < 9; ++i) {\n        sum += work(i);\n    }\n    return sum;\n}\n");
    storeLoops(project);
    project.write("damaged.ctprofile", "hello");
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-report-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    const auto call = [&](const char* tool, const std::string& args = "{}") { return mcp::toJsonText(client.call(tool, args)); };
    const auto has = [](const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; };
    EXPECT_TRUE(has(call("profile_list"), "\"profiles\":[]")) << call("profile_list");
    EXPECT_TRUE(has(call("profile_report"), "no profile is kept")) << call("profile_report");

    // One that is kept is the default. Another one is named.
    fs::path state;
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        for (const fs::directory_entry& entry : fs::directory_iterator(project.project().parent_path() / "workspaces")) {
            state = entry.path();
        }
        return !state.empty();
    }));
    fs::create_directories(state / "profiles");
    fs::copy_file(project.project() / "loops.ctprofile", state / "profiles" / "2026-12-30 14-05-09 tiny.ctprofile");
    const std::string list = call("profile_list");
    EXPECT_TRUE(has(list, "2026-12-30 14-05-09 tiny") && has(list, "\"samples\":100") && has(list, "tiny.exe")) << list;
    const std::string report = call("profile_report");
    EXPECT_TRUE(has(report, "\"name\":\"loops\"") && has(report, "\"line\":4") && has(report, "\"self\":90") && has(report, "for (int i = 0; i < 9; ++i) {")) << report;
    EXPECT_EQ(selectedTab(app).find(".ctprofile"), std::string::npos) << "no tab was opened";

    // What is typed counts.
    client.call("edit_document", "{\"path\":\"" + (project.project() / "loops.cpp").generic_string() + "\",\"line\":1,\"column\":1,\"endLine\":1,\"endColumn\":1,\"newText\":\"// one\\n\"}");
    const std::string one = call("profile_report", R"({"profile":"loops.ctprofile","function":"loops"})");
    EXPECT_TRUE(has(one, "\"line\":6") && has(one, "sum += work(i);") && has(one, "\"line\":5,\"endLine\":7")) << one;

    // What can't be had.
    EXPECT_TRUE(has(call("profile_report", R"({"function":"nowhere"})"), "no function called nowhere"));
    EXPECT_TRUE(has(call("profile_report", R"({"profile":"damaged.ctprofile"})"), "\"ok\":false"));
    EXPECT_TRUE(has(call("profile_report", R"({"profile":"..\\settings.json5"})"), "no such profile"));
    EXPECT_TRUE(has(call("profile_report", R"({"profile":"\\\\localhost\\C$\\a.ctprofile"})"), "network share"));
}

// Claude records a program with a planted hot loop, built for real, and finds the loop.
TEST(CodetoolsProfileMcp, ClaudeRecordsAndFindsThePlantedLoop) {
    if (!fs::exists(collector())) {
        GTEST_SKIP() << "no VSDiagnostics.exe";
    }
    ProfileProject project;
    project.write("main.cpp", std::string(kMain) + "// the end\n");
    project.write("mode.txt", "load");
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-record-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    const auto call = [&](const char* tool, const std::string& args = "{}") { return mcp::toJsonText(client.call(tool, args)); };
    const auto has = [](const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; };
    client.call("open_document", "{\"path\":\"" + (project.project() / "main.cpp").generic_string() + "\"}");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("toolbar.build.build.configure", "enabled") == "true"; }));

    // A Debug build is refused, without a dialog or a preset of its own making.
    EXPECT_TRUE(has(call("profile_stop"), "nothing is being recorded"));
    const std::string refused = call("profile_start", R"({"target":"tiny"})");
    EXPECT_TRUE(has(refused, "\"ok\":false") && has(refused, "isn't optimized") && has(refused, "anyway")) << refused;
    EXPECT_THROW(app.find("profileProblem"), std::exception) << "no dialog";
    EXPECT_FALSE(fs::exists(project.exe()));

    // Anyway. It doesn't end by itself.
    const std::string started = call("profile_start", R"({"target":"tiny","anyway":true,"waitSeconds":1})");
    EXPECT_TRUE(has(started, "\"ok\":true") && has(started, "profile_stop")) << started;
    EXPECT_TRUE(has(call("profile_start", R"({"target":"tiny","anyway":true})"), "already"));
    ASSERT_TRUE(programSays(app, "mode load")) << texts(app);
    EXPECT_TRUE(has(call("profile_list"), "\"state\":\"recording\"")) << call("profile_list");
    ::Sleep(2000);
    const std::string stopped = call("profile_stop");
    EXPECT_TRUE(has(stopped, "\"state\":\"done\"") && has(stopped, " tiny\"")) << stopped;
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        bool there = false;
        for (const guitest::DrawnItem& item : app.items("documentTabs")) {
            there = there || (item.kind == "tab" && item.text.find("tiny.ctprofile") != std::string::npos);
        }
        return there;
    }));
    EXPECT_EQ(selectedTab(app), "main.cpp") << "the new tab is behind it";
    EXPECT_FALSE(::DeleteFileW(project.exe().c_str())) << "it goes on running";

    const std::string report = call("profile_report");
    EXPECT_TRUE(has(report, "isn't optimized")) << report;
    const std::size_t loops = report.find("\"loops\":[");
    ASSERT_NE(loops, std::string::npos) << report;
    const std::string first = report.substr(loops, report.find('}', loops) - loops);
    EXPECT_TRUE(has(first, "\"function\":\"burn\"") && has(first, "for (int i = 0; i < 100000; ++i)") && has(first, "\"line\":7")) << report;
    const std::string burn = call("profile_report", R"({"function":"burn"})");
    EXPECT_TRUE(has(burn, "\"callers\":[{\"name\":\"main\"") && has(burn, "kept = kept * 3 + 1;")) << burn;
    EXPECT_TRUE(has(call("profile_start", R"({"anyway":true})"), "something runs")) << "the program still does";
    client.call("run_command", R"({"id":"debug.stop"})");
    ASSERT_TRUE(programSays(app, "tiny.exe stopped", std::chrono::seconds(10)));

    // One that is stopped while it is built, and one that doesn't build.
    EXPECT_TRUE(has(call("profile_start", R"({"target":"nothing","anyway":true})"), "nothing"));
    project.write("main.cpp", "int main() { return missing; }\n");
    const std::string broken = call("profile_start", R"({"anyway":true})");
    EXPECT_TRUE(has(broken, "\"state\":\"failed\"") && has(broken, "build did not succeed")) << broken;
    EXPECT_TRUE(has(call("profile_list"), "\"state\":\"failed\""));

    // To its own end, waited for: it may be over before a sample is taken.
    project.write("main.cpp", "#include <cstdio>\nvolatile unsigned long long kept = 0;\nint main() {\n    for (long long i = 0; i < 600000000; ++i) { kept = kept + 1; }\n    return 0;\n}\n");
    const std::string whole = call("profile_start", R"({"anyway":true})");
    EXPECT_TRUE(has(whole, "\"state\":\"done\"")) << whole << texts(app);
    EXPECT_EQ(project.kept(".ctprofile").size(), 2u);
    EXPECT_TRUE(has(call("profile_report"), "for (long long i = 0; i < 600000000; ++i)"));
    ASSERT_TRUE(app.closeWindow());
}

// Ctrl+F5 would start it on a host. A profile of it can't be made, and nothing may start there instead.
TEST(CodetoolsProfileMcp, AProgramForLinuxIsRefused) {
    if (!fs::exists(collector())) {
        GTEST_SKIP() << "no VSDiagnostics.exe";
    }
    ProfileProject project;
    std::string elf(64, '\0');   // a header is enough to know it by
    elf.replace(0, 6, "\x7f" "ELF\x02\x01");
    elf[16] = 2;
    elf[18] = 62;
    project.write("linux.bin", elf);
    std::ifstream in(project.project() / "CMakeLists.txt");
    const std::string lists(std::istreambuf_iterator<char>(in), {});
    project.write("CMakeLists.txt", lists + "\nadd_custom_command(TARGET tiny POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/linux.bin $<TARGET_FILE:tiny>)\n");
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-linux-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("toolbar.build.build.configure", "enabled") == "true"; }));
    const std::string answer = mcp::toJsonText(client.call("profile_start", R"({"target":"tiny","anyway":true})"));
    EXPECT_NE(answer.find("is a program for Linux, so it can't be profiled"), std::string::npos) << answer << texts(app);
    EXPECT_TRUE(project.kept(".ctprofile").empty());
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsProfileMcp, AStoredProfileOpensAsATab) {
    ProfileProject project;
    storeProfile(project);
    project.write("damaged.ctprofile", "hello");
    std::vector<std::string> arguments = project.arguments();
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-profile-" + std::to_string(::GetCurrentProcessId());
    arguments.back() = pipe;
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    const auto open = [&](const fs::path& file) { return client.call("open_document", "{\"path\":\"" + file.generic_string() + "\"}"); };
    open(project.project() / "stored.ctprofile");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return namesOf(shownRows(app, "function")) == "burn, other, away, main"; }))
        << namesOf(shownRows(app, "function"));
    EXPECT_EQ(namesOf(shownRows(app, "caller")), "main");
    EXPECT_EQ(labelText(app, "profilePicked"), "burn");
    EXPECT_EQ(labelText(app, "profileNote"), "Note: a note");
    EXPECT_EQ(app.tree("profileTree").rowTexts(), (std::vector<std::string>{ "100.0%  main  (100)", "60.0%  burn  (60)", "40.0%  other  (40)" }));
    picture(app, "profileRoot", "profile_tab.bmp");
    ASSERT_TRUE(app.closeWindow());

    guitest::App again(CODETOOLS_EXE, arguments);
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return namesOf(shownRows(again, "function")) == "burn, other, away, main"; })) << "open from the last time";
    guitest::McpClient second(pipe);
    second.call("open_document", "{\"path\":\"" + (project.project() / "damaged.ctprofile").generic_string() + "\"}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return selectedTab(again) == "damaged.ctprofile"; }));
    ASSERT_TRUE(again.closeWindow());
}
