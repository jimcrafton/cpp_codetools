// GUI tests of New File (docs/ide-plan.md, "New File"): Ctrl+N makes a .cpp/.h pair and opens it, "Add to target" lists the
// source in CMakeLists.txt and configures, and a folder's menu in the explorer makes files and folders there.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=NewFileGui*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* kTree = "explorerTree";

class Project {
public:
    Project() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_newfile_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project() / "src");
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(geo STATIC\n    src/box.cpp)\n");
        write("src/box.cpp", "int box() { return 1; }\n");
    }
    ~Project() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    // Before the app opens, with CMake's file API asked for: the app reads the targets from the reply.
    bool configure() const {
        const fs::path query = project() / "out" / "ninja-debug" / ".cmake" / "api" / "v1" / "query";
        fs::create_directories(query);
        std::ofstream(query / "codemodel-v2");
        const std::string command = "cmd /c \"\"C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat\" >nul 2>nul && cd /d \"" +
                                    project().string() + "\" && cmake --preset ninja-debug >nul 2>nul\"";
        return std::system(command.c_str()) == 0;
    }
    fs::path project() const { return root_ / "project"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::string read(const std::string& name) const {
        std::ifstream in(project() / name, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }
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

std::string selectedTab(guitest::App& app) {
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.selected) {
            return tab.text;
        }
    }
    return std::string();
}

std::string tabs(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        out += tab.text + "|";
    }
    return out;
}

bool rowShown(guitest::App& app, const std::string& row) {
    return waitFor(std::chrono::seconds(20), [&]() { app.findRow(kTree, row); return true; });
}

POINT rowPoint(guitest::App& app, const std::string& row) {
    const guitest::TreeRowInfo at = app.findRow(kTree, row);
    return POINT{ static_cast<LONG>(at.x + at.w / 3), static_cast<LONG>(at.y + at.h / 2) };
}

bool dialogOpen(guitest::App& app) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.find("newFileName").visible; });
}

// For a failure: what the dialog holds when it is still open, and what the IDE said.
std::string dialogState(guitest::App& app) {
    std::string out;
    try {
        out = "dialog open, name '" + app.textOf("newFileName") + "'";
    } catch (const std::exception&) {
        out = "dialog closed";
    }
    try {
        out += ", focus '" + app.focusedName() + "', status " + app.property("statusMessage", "text") + "\n" + app.textOf("outputText");
    } catch (const std::exception& e) {
        out += std::string(", ") + e.what();
    }
    return out;
}

} // namespace

TEST(NewFileGui, CtrlNMakesAPairInTheActiveDocumentsFolderAndOpensIt) {
    Project project;
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(rowShown(app, "src"));
    app.toggleRow(kTree, "src");
    ASSERT_TRUE(rowShown(app, "box.cpp"));
    app.doubleClickRow(kTree, "box.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("box.cpp", 0) == 0; })) << tabs(app);

    app.key('N', true);
    ASSERT_TRUE(dialogOpen(app));
    EXPECT_EQ(fs::path(app.textOf("newFileFolder")), project.project() / "src") << "the active document's";
    EXPECT_FALSE(app.find("newFileCreate").enabled) << "no name yet";
    EXPECT_FALSE(app.find("newFileTarget").visible) << "nothing is configured";
    app.type(L"box");   // the name has the focus
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.property("newFileHint", "text").find("box.cpp is already there") != std::string::npos; }))
        << app.property("newFileHint", "text");
    EXPECT_FALSE(app.find("newFileCreate").enabled);
    app.key('A', true);
    app.type(L"widget");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("newFileCreate").enabled; })) << app.property("newFileHint", "text");
    app.click("newFileCreate");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("widget.cpp", 0) == 0; })) << tabs(app);
    EXPECT_NE(tabs(app).find("widget.h"), std::string::npos) << tabs(app);
    EXPECT_EQ(project.read("src/widget.h"), "#pragma once\n\n");
    EXPECT_EQ(project.read("src/widget.cpp"), "#include \"widget.h\"\n\n");
    EXPECT_NE(app.textOf("cppEditorText").find("#include \"widget.h\""), std::string::npos);
    EXPECT_TRUE(rowShown(app, "widget.cpp")) << "the explorer sees it";
}

TEST(NewFileGui, AddToTargetListsTheSourceInCMakeListsAndConfigures) {
    Project project;
    ASSERT_TRUE(project.configure()) << "cmake --preset ninja-debug failed";
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(rowShown(app, "src"));
    app.toggleRow(kTree, "src");
    ASSERT_TRUE(rowShown(app, "box.cpp"));
    app.doubleClickRow(kTree, "box.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("box.cpp", 0) == 0; })) << tabs(app);

    app.chooseMenuItem("menuBar", "File", "New File...");
    ASSERT_TRUE(dialogOpen(app));
    EXPECT_TRUE(app.find("newFileTarget").visible);
    EXPECT_EQ(app.textOf("newFileTarget"), "geo") << "it has the folder's files";
    app.type(L"widget");
    app.key(VK_RETURN);

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("widget.cpp", 0) == 0; }))
        << tabs(app) << " " << dialogState(app);
    EXPECT_EQ(project.read("CMakeLists.txt"),
              "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(geo STATIC\n    src/box.cpp\n    src/widget.cpp)\n");
    EXPECT_TRUE(waitFor(std::chrono::minutes(3), [&]() {
        std::ifstream ninja(project.project() / "out" / "ninja-debug" / "build.ninja");
        std::ostringstream text;
        text << ninja.rdbuf();
        return text.str().find("widget.cpp") != std::string::npos;
    })) << "configured again: " << app.property("buildStatus", "text");
}

TEST(NewFileGui, AFoldersMenuInTheExplorerMakesFilesAndFoldersThere) {
    Project project;
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(rowShown(app, "src"));

    app.chooseContextMenuItem(rowPoint(app, "src"), "New Folder...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("lineInput").visible; }));
    app.type(L"shapes");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return fs::is_directory(project.project() / "src" / "shapes"); }));

    ASSERT_TRUE(rowShown(app, "src"));
    app.chooseContextMenuItem(rowPoint(app, "src"), "New File...");
    ASSERT_TRUE(dialogOpen(app));
    EXPECT_EQ(fs::path(app.textOf("newFileFolder")), project.project() / "src");
    app.click("newFileKind");   // focus; the arrows move the selection: newui design is the fourth kind
    for (int i = 0; i < 3; ++i) {
        app.key(VK_DOWN);
    }
    EXPECT_EQ(app.textOf("newFileKind"), "newui design (.newui)");
    app.click("newFileName");
    app.type(L"panel");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("panel.newui", 0) == 0; }))
        << tabs(app) << " " << app.property("statusMessage", "text") << " (the Designer opens the new design)";
    EXPECT_TRUE(fs::exists(project.project() / "src" / "panel.newui"));
}
