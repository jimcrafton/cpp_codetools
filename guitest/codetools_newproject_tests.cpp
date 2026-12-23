// GUI tests of New Project (docs/ide-plan.md, "New Project"): File > New Project... writes a template's files, opens the new
// folder, configures it and shows its main file; a bad name or Cancel writes nothing.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=NewProjectGui*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

// The open project is <root>/old, so New Project's location starts as <root>.
class Place {
public:
    Place() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_newproject_" + std::to_string(::GetTickCount64()));
        fs::create_directories(root_ / "old");
        std::ofstream(root_ / "old" / "notes.txt") << "notes\n";
    }
    ~Place() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    const fs::path& root() const { return root_; }
    std::string read(const std::string& name) const {
        std::ifstream in(root_ / name, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }
    std::vector<std::string> arguments() const {
        return { (root_ / "old").string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings" / "settings.json5").string(), "--no-mcp" };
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

void openDialog(guitest::App& app) {
    app.chooseMenuItem("menuBar", "File", "New Project...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("newProjectName").visible; }));
}

bool hintSays(guitest::App& app, const std::string& text) {
    return waitFor(std::chrono::seconds(5), [&]() { return app.property("newProjectHint", "text").find(text) != std::string::npos; });
}

bool buildSays(guitest::App& app, const std::string& text) {
    return waitFor(std::chrono::minutes(3), [&]() { return app.property("buildStatus", "text").find(text) != std::string::npos; });
}

} // namespace

TEST(NewProjectGui, AConsoleAppIsWrittenOpenedConfiguredAndBuilds) {
    Place place;
    guitest::App app(CODETOOLS_EXE, place.arguments());
    openDialog(app);
    EXPECT_EQ(app.textOf("newProjectTemplate"), "Console app");
    EXPECT_EQ(fs::path(app.textOf("newProjectLocation")), place.root()) << "beside the open project";
    EXPECT_TRUE(app.find("newProjectOptionRow").visible);
    EXPECT_FALSE(app.find("newProjectCreate").enabled) << "no name yet";
    app.type(L"hello");   // the name has the focus
    ASSERT_TRUE(hintSays(app, "Creates ")) << app.property("newProjectHint", "text");
    app.click("newProjectCreate");

    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("main.cpp", 0) == 0; })) << tabs(app);
    EXPECT_NE(place.read("hello/src/main.cpp").find("Hello from hello"), std::string::npos);
    EXPECT_FALSE(fs::exists(place.root() / "hello" / "tests"));
    ASSERT_TRUE(buildSays(app, "Configure succeeded")) << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_EQ(app.textOf("buildPreset"), "Debug");
    app.chooseMenuItem("menuBar", "Build", "Build");
    ASSERT_TRUE(buildSays(app, "Build succeeded")) << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(place.root() / "hello" / "out" / "debug" / "hello.exe"));
}

TEST(NewProjectGui, ABadNameSaysWhyAndCancelWritesNothing) {
    Place place;
    guitest::App app(CODETOOLS_EXE, place.arguments());
    openDialog(app);
    app.type(L"old");
    EXPECT_TRUE(hintSays(app, "not empty")) << app.property("newProjectHint", "text");
    EXPECT_FALSE(app.find("newProjectCreate").enabled);
    app.key('A', true);
    app.type(L"two words");
    EXPECT_TRUE(hintSays(app, "! ")) << app.property("newProjectHint", "text");
    app.key(VK_RETURN);
    EXPECT_TRUE(app.find("newProjectName").visible) << "Enter doesn't create it";
    app.key('A', true);
    app.type(L"fine");
    ASSERT_TRUE(hintSays(app, "Creates "));
    app.click("newProjectCancel");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        try {
            return !app.find("newProjectName").visible;
        } catch (const std::exception&) {
            return true;   // gone
        }
    }));
    EXPECT_FALSE(fs::exists(place.root() / "fine"));
}

TEST(NewProjectGui, ABobProgramIsWrittenAndOpened) {
    Place place;
    guitest::App app(CODETOOLS_EXE, place.arguments());
    openDialog(app);
    app.click("newProjectTemplate");   // focus; the arrows move the selection
    app.key(VK_DOWN);
    app.key(VK_DOWN);
    ASSERT_EQ(app.textOf("newProjectTemplate"), "bob program");
    EXPECT_FALSE(app.find("newProjectOptionRow").visible) << "it has nothing to tick";
    app.click("newProjectName");
    app.type(L"hello");
    ASSERT_TRUE(hintSays(app, "Creates ")) << app.property("newProjectHint", "text");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("hello.bob", 0) == 0; })) << tabs(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("buildPreset") == "debug"; })) << app.textOf("buildPreset");
    EXPECT_TRUE(fs::exists(place.root() / "hello" / "bob.json5"));
}
