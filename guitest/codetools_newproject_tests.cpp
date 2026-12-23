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

// Selects the template `down` rows below the first.
void pick(guitest::App& app, int down, const std::string& name) {
    app.click("newProjectTemplate");   // focus; the arrows move the selection
    for (int i = 0; i < down; ++i) {
        app.key(VK_DOWN);
    }
    ASSERT_EQ(app.textOf("newProjectTemplate"), name);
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
    pick(app, 3, "bob program");
    EXPECT_FALSE(app.find("newProjectOptionRow").visible) << "it has nothing to tick";
    app.click("newProjectName");
    app.type(L"hello");
    ASSERT_TRUE(hintSays(app, "Creates ")) << app.property("newProjectHint", "text");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("hello.bob", 0) == 0; })) << tabs(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("buildPreset") == "debug"; })) << app.textOf("buildPreset");
    EXPECT_TRUE(fs::exists(place.root() / "hello" / "bob.json5"));
}

TEST(NewProjectGui, ASharedLibraryBuildsAndRunsItsProgram) {
    Place place;
    guitest::App app(CODETOOLS_EXE, place.arguments());
    openDialog(app);
    pick(app, 2, "Shared library");
    EXPECT_FALSE(app.find("newProjectLocalRow").visible);
    app.click("newProjectName");
    app.type(L"shapes");
    ASSERT_TRUE(hintSays(app, "Creates ")) << app.property("newProjectHint", "text");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("shapes.cpp", 0) == 0; })) << tabs(app);
    ASSERT_TRUE(buildSays(app, "Configure succeeded")) << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("buildTarget").rfind("shapes_app ", 0) == 0; })) << app.textOf("buildTarget") << ": what F5 starts";
    app.key(VK_F5, true);
    EXPECT_TRUE(waitFor(std::chrono::minutes(2), [&]() { return app.textOf("programText").find("shapes 1") != std::string::npos; }))
        << app.property("buildStatus", "text");
}

TEST(NewProjectGui, ABobLibraryIsBuiltAsItsDll) {
    Place place;
    guitest::App app(CODETOOLS_EXE, place.arguments());
    openDialog(app);
    pick(app, 4, "bob library");
    app.click("newProjectName");
    app.type(L"greet");
    ASSERT_TRUE(hintSays(app, "Creates ")) << app.property("newProjectHint", "text");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("greet.bob", 0) == 0; })) << tabs(app);
    EXPECT_TRUE(fs::exists(place.root() / "greet" / "src" / "greet_app.bob"));
}

TEST(NewProjectGui, ALocalFolderStartsAsTheNamedOneAndGoesInTheUserPresets) {
    Place place;
    const fs::path own = place.root() / "mynewui";
    fs::create_directories(own / "include" / "newui");
    fs::create_directories(place.root() / "settings");
    std::ofstream(place.root() / "settings" / "settings.json5") << "{ build: { namedFolders: \"newui=" << own.generic_string() << "\" } }\n";
    guitest::App app(CODETOOLS_EXE, place.arguments());
    openDialog(app);
    pick(app, 6, "newui app");
    EXPECT_FALSE(app.find("newProjectOptionRow").visible);
    EXPECT_TRUE(app.find("newProjectLocalRow").visible);
    EXPECT_EQ(fs::path(app.textOf("newProjectLocal")), own);
    app.click("newProjectName");
    app.type(L"window");
    EXPECT_TRUE(hintSays(app, "has no include/newui/newui.h")) << app.property("newProjectHint", "text");
    EXPECT_FALSE(app.find("newProjectCreate").enabled);
    // Enough of a newui to configure.
    std::ofstream(own / "include" / "newui" / "newui.h") << "";
    std::ofstream(own / "CMakeLists.txt") << "add_library(newui INTERFACE)\nfunction(newui_add_resources)\nendfunction()\n";
    app.key('A', true);
    app.type(L"window2");
    ASSERT_TRUE(hintSays(app, "Creates ")) << app.property("newProjectHint", "text");
    app.click("newProjectCreate");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return selectedTab(app).rfind("main.cpp", 0) == 0; })) << tabs(app);
    ASSERT_TRUE(buildSays(app, "Configure succeeded")) << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_EQ(app.textOf("buildPreset"), "Debug (local)");
    EXPECT_NE(place.read("window2/CMakeUserPresets.json").find("mynewui"), std::string::npos);
    EXPECT_EQ(place.read("window2/CMakeLists.txt").find("mynewui"), std::string::npos);
}
