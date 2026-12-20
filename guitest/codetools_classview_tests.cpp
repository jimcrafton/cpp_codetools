// GUI tests of the class view in the explorer's Symbols view (docs/class-view-plan.md §3.1, CL-1 exit test).
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=ClassView*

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

class TempFolder {
public:
    explicit TempFolder(const std::string& prefix) {
        path_ = fs::temp_directory_path() / (prefix + std::to_string(::GetTickCount64()));
        fs::create_directories(path_ / "project");
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    fs::path project() const { return path_ / "project"; }
    fs::path session() const { return path_ / "session.json5"; }
    void write(const std::string& name, const std::string& text) const {
        std::ofstream(project() / name, std::ios::binary) << text;
    }

private:
    fs::path path_;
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

const char* kTree = "explorerTree";

// The first visible row containing `text`, or a row with empty text.
guitest::TreeRowInfo rowWith(guitest::App& app, const std::string& text) {
    for (const guitest::TreeRowInfo& row : app.tree(kTree, 400).rows()) {
        if (row.text.find(text) != std::string::npos) {
            return row;
        }
    }
    return guitest::TreeRowInfo();
}

bool hasRow(guitest::App& app, const std::string& text) {
    return !rowWith(app, text).text.empty();
}

// Wheels the tree until the row is inside it, as a user would (a row's rect is where it is, scrolled out or not).
void reveal(guitest::App& app, const std::string& text) {
    const guitest::ScreenRect box = app.find(kTree);
    for (int i = 0; i < 200; ++i) {
        const guitest::TreeRowInfo row = rowWith(app, text);
        if (row.text.empty() || (row.y >= box.y && row.y + row.h <= box.y + box.h)) {
            return;
        }
        app.wheel(kTree, row.y < box.y ? 1 : -1);
    }
}

// Opens the row (once it shows) if it is closed.
void open(guitest::App& app, const std::string& text) {
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return hasRow(app, text); })) << "no row " << text;
    reveal(app, text);
    if (!rowWith(app, text).expanded) {
        app.toggleRow(kTree, text);
    }
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return rowWith(app, text).expanded; }))
        << text << " stays closed: " << app.tree(kTree, 30).raw();
}

POINT centerOf(const guitest::TreeRowInfo& row) {
    return POINT{ static_cast<LONG>(row.x + row.w / 2), static_cast<LONG>(row.y + row.h / 2) };
}

// The 1-based line of the first line of `file` containing `text` (0: none).
std::size_t lineOf(const fs::path& file, const std::string& text) {
    std::ifstream in(file);
    std::string line;
    std::size_t number = 0;
    while (std::getline(in, line)) {
        ++number;
        if (line.find(text) != std::string::npos) {
            return number;
        }
    }
    return 0;
}

void showClassesOnly(guitest::App& app) {
    app.clickSegment("explorerModes", 1);   // Symbols
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("chipClassesOnly").visible; }));
    app.click("chipClassesOnly");
    ASSERT_EQ(app.property("chipClassesOnly", "checked"), "true");
}

} // namespace

// On this repo: with Classes only, find DesignerView, see its bases, jump to a method's definition; a field shows its
// relationship badge.
TEST(ClassView, DesignerViewOnThisRepo) {
    TempFolder session("codetools_gui_classview_repo_");
    const fs::path repo = fs::path(CPPTOOLS_SOURCE_DIR);
    guitest::App app(CODETOOLS_EXE, { repo.string(), "--session", session.session().string(), "--no-mcp" });
    // The Ninja tree: the first preset's (Visual Studio's) build/ may not be configured since files were added, and a
    // .cpp no build lists is not indexed.
    app.click("buildPreset");
    app.key(VK_ESCAPE);   // the list closed, the control focused: Down steps through the presets
    for (int i = 0; i < 10 && app.textOf("buildPreset") != "Ninja Debug"; ++i) {
        app.key(VK_DOWN);
    }
    ASSERT_EQ(app.textOf("buildPreset"), "Ninja Debug");
    ASSERT_TRUE(waitFor(std::chrono::minutes(10), [&]() {
        return app.property("statusLabel", "text").find("CMake: ninja-debug") != std::string::npos;   // a Label: its property
    })) << app.property("statusLabel", "text");
    showClassesOnly(app);
    ASSERT_FALSE(HasFatalFailure());
    app.click("filterInput");
    app.type(L"DesignerView");

    // The whole repo is indexed first (from its cache when there is one).
    // Filtered: a few namespaces, nothing else.
    ASSERT_TRUE(waitFor(std::chrono::minutes(10), [&]() {
        return hasRow(app, "namespace CodeToolsVsix") && app.tree(kTree).number("count") < 20;
    })) << app.tree(kTree, 40).raw();
    open(app, "namespace CodeToolsVsix");
    ASSERT_FALSE(HasFatalFailure());
    open(app, "class DesignerView   ");
    ASSERT_FALSE(HasFatalFailure());

    // Its bases: newui is outside the project.
    open(app, "Bases");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return hasRow(app, "newui::SubView   outside the project"); }))
        << app.tree(kTree, 80).raw();

    // The public section starts open; a method's Go to Definition opens the .cpp at its line.
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return hasRow(app, "addComponent()"); })) << app.tree(kTree, 80).raw();
    const std::size_t definition = lineOf(repo / "extension/NativeEditControls/DesignerView.cpp", "DesignerView::addComponent(");
    ASSERT_NE(definition, 0u);
    EXPECT_TRUE(rowWith(app, "public   (").expanded) << "the public section starts open";
    reveal(app, "addComponent()");
    std::printf("[ class view ] %s\n", rowWith(app, "addComponent()").text.c_str());
    app.chooseContextMenuItem(centerOf(rowWith(app, "addComponent()")), "Go to Definition");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() {
        return app.textOf("cppEditorText").find("DesignerView::addComponent(") != std::string::npos;
    }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return static_cast<std::size_t>(app.caret("cppEditorText").number("line")) == definition;
    })) << "caret line " << app.caret("cppEditorText").number("line") << ", definition " << definition;

    // A field with its relationship: the hover ghost is created with createOwned.
    open(app, "private   (");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return hasRow(app, "hoverGhost_"); }));
    const std::string ghost = rowWith(app, "hoverGhost_").text;
    EXPECT_NE(ghost.find("owns"), std::string::npos) << ghost;
    std::printf("[ class view ] %s\n", ghost.c_str());
}

// A folder using the real newui headers: a newui::Button* field made with createOwned shows "owns"; editing a field's
// type in the open buffer updates its row and badge, with the tree as it was.
TEST(ClassView, AnEditedFieldFollowsTheBuffer) {
    TempFolder folder("codetools_gui_classview_edit_");
    const fs::path newui = fs::path(CPPTOOLS_SOURCE_DIR) / "3rdparty/newui";
    folder.write("compile_flags.txt", "-xc++\n-std=c++17\n-DNOMINMAX\n-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH\n-I" +
                 (newui / "include").generic_string() + "\n-I" + (newui / "3rdparty/blend2d").generic_string() + "\n");
    folder.write("panel.h",
        "#pragma once\n"
        "#include <newui/controls.h>\n"
        "#include <newui/subview.h>\n"
        "class Panel : public newui::SubView {\n"
        "public:\n"
        "    Panel();\n"
        "private:\n"
        "    newui::Button* ok_ = nullptr;\n"
        "    int count_ = 0;\n"
        "};\n");
    folder.write("panel.cpp", "#include \"panel.h\"\nPanel::Panel() { ok_ = createOwned<newui::Button>(); }\n");
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    showClassesOnly(app);
    ASSERT_FALSE(HasFatalFailure());

    open(app, "class Panel   ");
    ASSERT_FALSE(HasFatalFailure());
    open(app, "private   (");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return hasRow(app, "ok_"); })) << app.tree(kTree).raw();
    const std::string ok = rowWith(app, "ok_").text;
    EXPECT_NE(ok.find("owns"), std::string::npos) << ok;
    EXPECT_EQ(rowWith(app, "count_").text, "count_   int");

    // The header in the editor: `int` of count_ becomes a button pointer, typed, not saved.
    app.doubleClickRow(kTree, "class Panel   ");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("count_") != std::string::npos; }));
    const std::size_t at = app.textOf("cppEditorText").find("int count_");
    ASSERT_NE(at, std::string::npos);
    app.clickAt(app.textPoint("cppEditorText", at + 3));   // after `int`
    for (int i = 0; i < 3; ++i) {
        app.key(VK_BACK);
    }
    app.type(L"newui::Button*");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return rowWith(app, "count_").text.find("Button") != std::string::npos; }))
        << app.tree(kTree).raw() << "\n" << app.textOf("cppEditorText");
    const guitest::TreeRowInfo count = rowWith(app, "count_");
    EXPECT_EQ(count.text, "count_   newui::Button *   ownership unknown") << "a component, not created by the class";
    // Nothing collapsed, and the caret's row (Follow caret) is still the one selected.
    EXPECT_TRUE(rowWith(app, "class Panel   ").expanded);
    EXPECT_TRUE(rowWith(app, "private   (").expanded);
    EXPECT_TRUE(count.selected) << app.tree(kTree).raw();
    std::printf("[ class view ] %s | %s\n", rowWith(app, "ok_").text.c_str(), count.text.c_str());

    // Closed without saving: the file again.
    app.pressKey('W', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().find("panel.h") != std::string::npos; }));
    app.key('N');
    EXPECT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return rowWith(app, "count_").text == "count_   int"; }))
        << app.tree(kTree).raw();
}
