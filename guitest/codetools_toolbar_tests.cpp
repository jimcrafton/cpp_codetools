// The IDE's toolbars (docs/feature-roadmap.md 39). Run directly:
//   <build>\guitest\codetools_guitests.exe --gtest_filter=ToolbarGui.*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;

class Folder {
public:
    Folder() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_toolbar_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        std::ofstream(file("a.txt"), std::ios::binary) << "one\n";
        std::ofstream(file("b.txt"), std::ios::binary) << "two\n";
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path file(const std::string& name) const { return project() / name; }
    std::string read(const std::string& name) const {
        std::ifstream in(file(name), std::ios::binary);
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }
    std::vector<std::string> arguments() const {
        return { project().string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp" };
    }

private:
    fs::path root_;
};

bool waitFor(const std::function<bool()>& condition) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (condition()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

const std::string kBar = "toolbar.standard.";

bool enabledIs(guitest::App& app, const std::string& command, bool enabled) {
    return waitFor([&]() { return app.find(kBar + command).enabled == enabled; });
}

void open(guitest::App& app, const std::string& name, const std::string& text) {
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor([&]() { app.findRow("explorerTree", name); return true; }));
    app.doubleClickRow("explorerTree", name);
    ASSERT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find(text) != std::string::npos; }));
}

}  // namespace

TEST(ToolbarGui, UndoRedoAndSaveFollowTheActiveDocument) {
    Folder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    for (const char* command : { "file.save", "file.saveAll", "edit.undo", "edit.redo", "edit.find" }) {
        EXPECT_TRUE(enabledIs(app, command, false)) << command << ": nothing is open";
    }
    for (const char* command : { "file.newFile", "file.openFolder", "file.openFile" }) {
        EXPECT_TRUE(enabledIs(app, command, true)) << command;
    }
    open(app, "a.txt", "one");
    EXPECT_TRUE(enabledIs(app, "file.save", true));
    EXPECT_TRUE(enabledIs(app, "file.saveAll", false));
    EXPECT_TRUE(enabledIs(app, "edit.undo", false));

    app.clickAt(app.textPoint("cppEditorText", 0));
    app.type(L"x");
    ASSERT_TRUE(enabledIs(app, "edit.undo", true));
    EXPECT_TRUE(enabledIs(app, "file.saveAll", true));
    app.click(kBar + "edit.undo");
    ASSERT_TRUE(enabledIs(app, "edit.redo", true));
    EXPECT_EQ(app.textOf("cppEditorText").find("one"), 0u);
    app.click(kBar + "edit.redo");
    EXPECT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("xone") == 0; })) << app.textOf("cppEditorText");
    app.type(L"y");   // the buttons left the keyboard with the text
    EXPECT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("xyone") == 0; })) << app.textOf("cppEditorText");

    app.click(kBar + "file.saveAll");
    EXPECT_TRUE(enabledIs(app, "file.saveAll", false));
    EXPECT_EQ(folder.read("a.txt"), "xyone\n");
    app.doubleClickRow("explorerTree", "b.txt");
    ASSERT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("two") == 0; }));
    EXPECT_TRUE(enabledIs(app, "edit.undo", false)) << "the other document has its own history";
}

TEST(ToolbarGui, FindTakesTheKeyboardAndATooltipNamesTheKey) {
    Folder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.txt", "one");
    app.click(kBar + "edit.find");
    app.type(L"on");
    EXPECT_TRUE(waitFor([&]() { return app.focusedName().find("ind") != std::string::npos; })) << app.focusedName();
    EXPECT_EQ(app.textOf("cppEditorText").find("one"), 0u) << app.textOf("cppEditorText");
    app.hoverAt(app.find(kBar + "file.save").center());
    EXPECT_TRUE(waitFor([&]() { return app.tooltipText() == "Save (Ctrl+S)"; })) << app.tooltipText();
}
