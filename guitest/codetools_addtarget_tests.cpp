// GUI tests of Add Target (docs/ide-plan.md, "Add Target"): the "+" of the explorer's Products view adds targets, sources and
// links to a CMake project, and targets and modules to a bob one.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=AddTargetGui*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using std::chrono::seconds;

const char* kTree = "explorerTree";
constexpr int kProducts = 2;   // explorerModes' segment

class Project {
public:
    Project() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_addtarget_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project() / "src");
    }
    ~Project() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    void cmake() const {
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", kRoot);
        write("src/box.cpp", "int box() { return 1; }\n");
        write("src/spare.cpp", "int spare() { return 2; }\n");
        const fs::path query = project() / "out" / "ninja-debug" / ".cmake" / "api" / "v1" / "query";
        fs::create_directories(query);
        std::ofstream(query / "codemodel-v2");
        const std::string command = "cmd /c \"\"C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat\" >nul 2>nul && cd /d \"" +
                                    project().string() + "\" && cmake --preset ninja-debug >nul 2>nul\"";
        ASSERT_EQ(std::system(command.c_str()), 0) << "cmake --preset ninja-debug failed";
    }
    void bob() const {
        write("bob.json5", "{\n    // mine\n    targets: [\n        { name: \"hello\", main: \"src/hello.bob\" },\n    ],\n}\n");
        write("src/hello.bob", "program hello, 0.1.0\n{\n    msg main: (args: array) -> int32 {\n        return 0;\n    }\n}\n");
    }
    fs::path project() const { return root_ / "project"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::string read(const std::string& name) const {
        std::ifstream in(project() / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    std::vector<std::string> arguments() const { return { project().string(), "--session", (root_ / "session.json5").string(), "--no-mcp" }; }

    static constexpr const char* kRoot = "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(geo STATIC\n    src/box.cpp)\n";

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

std::string rows(guitest::App& app) {
    std::string out;
    for (const guitest::TreeRowInfo& row : app.tree(kTree, 100).rows()) {
        out += row.text + "\n";
    }
    return out;
}

bool rowShown(guitest::App& app, const std::string& row, std::chrono::milliseconds timeout = seconds(20)) {
    return waitFor(timeout, [&]() { app.findRow(kTree, row); return true; });
}

// The row's "+" (ExplorerItem::addLeft): 18 wide, a small margin from the right edge.
void clickAdd(guitest::App& app, const std::string& row, bool opensMenu = false) {
    const guitest::TreeRowInfo at = app.findRow(kTree, row);
    const double scale = app.windowDpi() / 96.0;
    app.clickAt(POINT{ static_cast<LONG>(at.x + at.w - 15 * scale), static_cast<LONG>(at.y + at.h / 2) }, true, !opensMenu);
}

bool fieldShown(guitest::App& app, bool shown = true) {
    return waitFor(seconds(10), [&]() {
        bool visible = false;
        try {
            visible = app.find("inlineEditText").visible;
        } catch (const std::exception&) {
        }
        return visible == shown;
    });
}

std::string error(guitest::App& app) { return app.find("inlineEditError").visible ? app.property("inlineEditError", "text") : std::string(); }

std::string selectedTab(guitest::App& app) {
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.selected) {
            return tab.text;
        }
    }
    return std::string();
}

bool opened(guitest::App& app, const std::string& file) {
    return waitFor(seconds(20), [&]() { return selectedTab(app).rfind(file, 0) == 0; });
}

// Not "configuring..." any more.
bool settled(guitest::App& app, const std::string& row) {
    return waitFor(std::chrono::minutes(2), [&]() { return app.findRow(kTree, row).text.find("configuring") == std::string::npos; });
}

} // namespace

TEST(AddTargetGui, PlusOnAHeadingNamesANewTargetInPlace) {
    Project project;
    ASSERT_NO_FATAL_FAILURE(project.cmake());
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", kProducts);
    ASSERT_TRUE(rowShown(app, "Applications")) << "empty, and shown\n" << rows(app);
    ASSERT_TRUE(rowShown(app, "Tests")) << rows(app);

    // Escape and a click elsewhere write nothing.
    clickAdd(app, "Applications");
    ASSERT_TRUE(fieldShown(app)) << rows(app);
    EXPECT_EQ(app.textOf("inlineEditText"), "app") << "suggested";
    EXPECT_EQ(app.tooltipText(), "") << "the +'s tooltip goes when it is clicked";
    app.key(VK_ESCAPE);
    ASSERT_TRUE(fieldShown(app, false));
    clickAdd(app, "Applications");
    ASSERT_TRUE(fieldShown(app));
    app.clickRow(kTree, "Tests");
    ASSERT_TRUE(fieldShown(app, false));
    EXPECT_FALSE(fs::exists(project.project() / "app"));
    EXPECT_EQ(project.read("CMakeLists.txt"), Project::kRoot);

    // A refused name keeps the field, with the reason.
    clickAdd(app, "Applications");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"geo");   // the suggestion is selected
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(seconds(5), [&]() { return error(app).find("already") != std::string::npos; })) << error(app);
    app.key('A', true);
    app.type(L"viewer");
    app.key(VK_RETURN);
    ASSERT_TRUE(opened(app, "main.cpp")) << error(app) << app.property("statusMessage", "text");
    EXPECT_EQ(project.read("CMakeLists.txt"), std::string(Project::kRoot) + "add_subdirectory(viewer)\n");
    EXPECT_TRUE(rowShown(app, "viewer")) << "at once\n" << rows(app);
    EXPECT_TRUE(settled(app, "viewer")) << rows(app);
    EXPECT_TRUE(rowShown(app, "viewer   executable")) << rows(app);
}

TEST(AddTargetGui, LibrariesAsksWhichKindAndTestsAsksBeforeDownloading) {
    Project project;
    ASSERT_NO_FATAL_FAILURE(project.cmake());
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", kProducts);
    ASSERT_TRUE(rowShown(app, "Libraries")) << rows(app);
    clickAdd(app, "Libraries", true);
    app.choosePopupItem("Shared library (DLL)");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"dyn");
    app.key(VK_RETURN);
    ASSERT_TRUE(opened(app, "dyn.cpp")) << error(app);
    EXPECT_NE(project.read("dyn/CMakeLists.txt").find("add_library(dyn SHARED"), std::string::npos);
    EXPECT_TRUE(settled(app, "dyn")) << rows(app);

    clickAdd(app, "Tests");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"geo_tests");
    app.pressKey(VK_RETURN);
    ASSERT_TRUE(waitFor(seconds(10), [&]() { return app.messageBoxText().find("GoogleTest") != std::string::npos; }));
    app.pressKey('N');
    ASSERT_TRUE(waitFor(seconds(10), [&]() { return app.messageBoxText().empty(); }));
    app.waitIdle();
    EXPECT_FALSE(fs::exists(project.project() / "geo_tests")) << "No adds nothing";
}

TEST(AddTargetGui, PlusOnSourcesAndLinksAddsToTheTarget) {
    Project project;
    ASSERT_NO_FATAL_FAILURE(project.cmake());
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", kProducts);
    ASSERT_TRUE(rowShown(app, "Libraries")) << rows(app);
    for (const char* row : { "Libraries", "geo", "Build Time" }) {
        if (std::string(row) != "Libraries" || rows(app).find("geo") == std::string::npos) {
            app.toggleRow(kTree, row);
        }
    }
    ASSERT_TRUE(rowShown(app, "Links")) << "empty, and shown\n" << rows(app);

    clickAdd(app, "Sources");
    ASSERT_TRUE(fieldShown(app));
    EXPECT_TRUE(waitFor(seconds(5), [&]() { return app.find("inlineEditCompletions").visible; })) << "spare.cpp is offered";
    app.type(L"spare.cpp");
    app.key(VK_RETURN);
    ASSERT_TRUE(opened(app, "spare.cpp")) << error(app);
    EXPECT_TRUE(settled(app, "spare.cpp")) << rows(app);

    clickAdd(app, "Sources");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"fresh.cpp");
    app.key(VK_RETURN);
    ASSERT_TRUE(opened(app, "fresh.cpp")) << error(app);
    EXPECT_TRUE(fs::exists(project.project() / "src" / "fresh.cpp"));
    EXPECT_TRUE(settled(app, "fresh.cpp")) << rows(app);

    clickAdd(app, "Links");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"ws2_32");
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(seconds(10), [&]() { return project.read("CMakeLists.txt").find("ws2_32") != std::string::npos; })) << error(app);
    EXPECT_EQ(project.read("CMakeLists.txt"),
              "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(geo STATIC\n    src/box.cpp\n    src/fresh.cpp\n    src/spare.cpp)\n"   // a sorted list stays sorted
              "target_link_libraries(geo PRIVATE ws2_32)\n");
}

TEST(AddTargetGui, ABobProjectsTargetsAndModules) {
    Project project;
    project.bob();
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", kProducts);
    ASSERT_TRUE(rowShown(app, "Applications")) << rows(app);
    EXPECT_EQ(rows(app).find("Tests"), std::string::npos) << "bob has no test kind";
    clickAdd(app, "Libraries", true);
    app.choosePopupItem("Static library");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"geo");
    app.key(VK_RETURN);
    ASSERT_TRUE(opened(app, "geo.bob")) << error(app);
    EXPECT_NE(project.read("bob.json5").find("// mine"), std::string::npos);
    EXPECT_NE(project.read("bob.json5").find("{ name: \"geo\", main: \"src/geo.bob\", kind: \"lib\" }"), std::string::npos) << project.read("bob.json5");
    EXPECT_TRUE(rowShown(app, "geo   static library")) << rows(app);

    if (rows(app).find("hello") == std::string::npos) {
        app.toggleRow(kTree, "Applications");
    }
    app.toggleRow(kTree, "hello");
    app.toggleRow(kTree, "Build Time");
    ASSERT_TRUE(rowShown(app, "Modules")) << rows(app);
    clickAdd(app, "Modules");
    ASSERT_TRUE(fieldShown(app));
    app.type(L"shapes");
    app.key(VK_RETURN);
    ASSERT_TRUE(opened(app, "shapes.bob")) << error(app);
    EXPECT_NE(project.read("src/hello.bob").find("program hello, 0.1.0\nimport shapes;\n{"), std::string::npos) << project.read("src/hello.bob");
    EXPECT_TRUE(rowShown(app, "shapes")) << rows(app);
}
