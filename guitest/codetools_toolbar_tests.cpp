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
        const auto label = [](const char* name, int left, int top) {
            return std::string("{ type: \"Label\", name: \"") + name + "\", text: \"" + name + "\", layoutParams: { type: \"AnchorLayoutParams\", " +
                "anchors: [\"Left\", \"Top\"], leftMargin: " + std::to_string(left) + ", topMargin: " + std::to_string(top) + ", width: 90, height: 24 } }";
        };
        std::ofstream(file("form.newui"), std::ios::binary)
            << "{\n  title: \"Form\",\n  rootView: { type: \"RootView\", childViews: [\n    " << label("alphaLabel", 40, 40) << ",\n    "
            << label("betaLabel", 120, 100) << " ] }\n}\n";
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
    std::string settings() const {
        std::ifstream in(root_ / "settings.json5", std::ios::binary);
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
    std::string rows;
    ASSERT_TRUE(waitFor([&]() {
        rows.clear();
        for (const guitest::TreeRowInfo& row : app.tree("explorerTree", 50).rows()) {
            rows += row.text + "\n";
        }
        app.findRow("explorerTree", name);
        return true;
    })) << "the tree shows:\n" << rows;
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
    EXPECT_TRUE(waitFor([&]() { return app.textOf("findInput") == "on"; })) << app.textOf("findInput");
    EXPECT_EQ(app.textOf("cppEditorText").find("one"), 0u) << app.textOf("cppEditorText");
    app.hoverAt(app.find(kBar + "file.save").center());
    EXPECT_TRUE(waitFor([&]() { return app.tooltipText() == "Save (Ctrl+S)"; })) << app.tooltipText();
}

// The Designer's toolbar (TB-2): there with a Designer tab, gone with another.
TEST(ToolbarGui, TheDesignerToolbarShowsWithADesignerTabAndArrangesTheSelection) {
    Folder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    const std::string bar = "toolbar.designer.designer.";
    const auto enabled = [&](const std::string& command, bool wanted) { return waitFor([&]() { return app.find(bar + command).enabled == wanted; }); };
    const auto checked = [&](const std::string& command, const char* wanted) {
        return waitFor([&]() { return app.property(bar + command, "checked") == wanted; });
    };
    ASSERT_TRUE(waitFor([&]() { app.resizeWindow(1500, 950); return true; })) << "no window";
    open(app, "a.txt", "one");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_FALSE(app.find("toolbar.designer").visible);
    app.doubleClickRow("explorerTree", "form.newui");
    ASSERT_TRUE(waitFor([&]() { return app.find("alphaLabel").visible; }));
    ASSERT_TRUE(waitFor([&]() { return app.find("toolbar.designer").visible; }));
    EXPECT_THROW(app.find("workspaceTopBar"), std::exception) << "the bar in the tab is gone";
    EXPECT_EQ(app.textOf("designerSurface"), "View Designer");
    EXPECT_TRUE(checked("design", "true"));

    EXPECT_GT(app.find("workspaceToolboxPane").w, 200) << "its own width, whatever size the editor was made at";
    const double canvas = app.find("workspaceCanvasWell").w;
    app.click(bar + "toolbox");
    app.click(bar + "properties");
    EXPECT_TRUE(waitFor([&]() { return app.find("workspaceCanvasWell").w > canvas + 500; })) << app.find("workspaceCanvasWell").w;
    EXPECT_TRUE(checked("toolbox", "false"));
    EXPECT_FALSE(app.find("workspaceToolboxPane").visible);

    EXPECT_FALSE(app.find(bar + "alignLeft").enabled);
    EXPECT_FALSE(app.find(bar + "bringToFront").enabled);
    app.click("workspaceCanvasWell");   // the first click activates the Designer's window
    app.clickAt(app.find("alphaLabel").center());
    EXPECT_TRUE(enabled("bringToFront", true));
    app.modifiedClickAt(app.find("betaLabel").center(), true, false, false);
    ASSERT_TRUE(enabled("alignLeft", true));
    EXPECT_FALSE(app.find(bar + "spaceVertically").enabled) << "that takes three";
    app.click(bar + "alignLeft");
    EXPECT_TRUE(waitFor([&]() { return app.find("alphaLabel").x == app.find("betaLabel").x; })) << app.find("alphaLabel").x;
    ASSERT_TRUE(enabledIs(app, "edit.undo", true));
    app.click(kBar + "edit.undo");
    EXPECT_TRUE(waitFor([&]() { return app.find("alphaLabel").x < app.find("betaLabel").x; }));

    app.click(bar + "source");
    EXPECT_TRUE(checked("source", "true"));
    EXPECT_TRUE(checked("design", "false"));
    EXPECT_TRUE(enabled("alignLeft", false));
    app.click(bar + "design");
    EXPECT_TRUE(checked("design", "true"));

    app.doubleClickRow("explorerTree", "a.txt");
    EXPECT_TRUE(waitFor([&]() { return !app.find("toolbar.designer").visible; }));
}

// The user's choice of toolbars (TB-4), kept in the settings file.
TEST(ToolbarGui, AHiddenToolbarStaysHiddenAfterARestartUntilReset) {
    Folder folder;
    {
        guitest::App app(CODETOOLS_EXE, folder.arguments());
        ASSERT_TRUE(waitFor([&]() { return app.find("toolbar.debug").visible; }));
        app.chooseSubmenuItem("menuBar", "View", "Toolbars", "Debug");
        EXPECT_TRUE(waitFor([&]() { return !app.find("toolbar.debug").visible; }));
        EXPECT_TRUE(waitFor([&]() { return folder.settings().find("debug hidden") != std::string::npos; })) << folder.settings();
    }
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    ASSERT_TRUE(waitFor([&]() { return app.find("toolbar.standard").visible; }));
    EXPECT_FALSE(app.find("toolbar.debug").visible);
    bool listed = false;
    for (const guitest::MenuEntry& entry : app.openSubmenu("menuBar", "View", "Toolbars")) {
        listed = listed || entry.text == "Debug";
        EXPECT_TRUE(entry.separator || entry.hasSubmenu || entry.checked == (entry.text != "Debug")) << entry.text;
    }
    EXPECT_TRUE(listed);
    app.closeMenu(2);
    app.chooseMenuItem("menuBar", "View", "Reset Toolbars");
    EXPECT_TRUE(waitFor([&]() { return app.find("toolbar.debug").visible; }));
    EXPECT_TRUE(waitFor([&]() { return folder.settings().find("hidden") == std::string::npos; })) << folder.settings();
}

TEST(ToolbarGui, ARightClickOpensTheToolbarMenuAndWhatDoesNotFitGoesInAMenu) {
    Folder folder;
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.txt", "one");
    ASSERT_FALSE(HasFatalFailure());
    app.clickAt(app.textPoint("cppEditorText", 0));
    app.type(L"x");
    ASSERT_TRUE(enabledIs(app, "edit.undo", true));
    // On a button that would do something: a right click only opens the menu.
    app.chooseContextSubmenuItem(app.find(kBar + "edit.undo").center(), "Show Text", "Standard");
    EXPECT_TRUE(waitFor([&]() { return app.property(kBar + "edit.undo", "text").find("Undo") != std::string::npos; }))
        << app.property(kBar + "edit.undo", "text");
    EXPECT_EQ(app.textOf("cppEditorText").find("xone"), 0u) << "nothing was undone: " << app.textOf("cppEditorText");
    EXPECT_FALSE(app.find("toolbar.standard.overflow").visible);

    app.resizeWindow(480, 700);
    ASSERT_TRUE(waitFor([&]() { return app.find("toolbar.standard.overflow").visible; }));
    EXPECT_FALSE(app.find(kBar + "edit.find").visible);
    bool find = false;
    for (const guitest::MenuEntry& entry : app.openPopupBy("toolbar.standard.overflow")) {
        find = find || (entry.text == "Find" && entry.enabled);
    }
    ASSERT_TRUE(find);
    app.choosePopupItem("Find");
    EXPECT_TRUE(waitFor([&]() { return app.find("findInput").visible; }));
}
