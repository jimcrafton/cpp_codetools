// GUI test of class diagram documents (docs/class-view-plan.md §3.2, CL-2 exit test).
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=ClassDiagram*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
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

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

const char* kTree = "explorerTree";
const char* kCanvas = "diagramCanvas";

guitest::TreeRowInfo rowWith(guitest::App& app, const std::string& text) {
    for (const guitest::TreeRowInfo& row : app.tree(kTree, 400).rows()) {
        if (row.text.find(text) != std::string::npos) {
            return row;
        }
    }
    return guitest::TreeRowInfo();
}

// What the canvas draws, of one kind.
std::vector<guitest::DrawnItem> drawn(guitest::App& app, const std::string& kind) {
    std::vector<guitest::DrawnItem> out;
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        if (item.kind == kind) {
            out.push_back(item);
        }
    }
    return out;
}

// The first item of `kind` whose text is `text` (and in box `parent`, when given); kind "" when none.
guitest::DrawnItem itemWith(guitest::App& app, const std::string& kind, const std::string& text, const std::string& parent = "") {
    for (const guitest::DrawnItem& item : drawn(app, kind)) {
        if (item.text == text && (parent.empty() || item.parent == parent)) {
            return item;
        }
    }
    return guitest::DrawnItem();
}

std::string describe(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        out += "  " + item.kind + ": " + item.text + (item.detail.empty() ? "" : " [" + item.detail + "]") +
               (item.parent.empty() ? "" : " in " + item.parent) + (item.folded ? " (folded)" : "") + "\n";
    }
    return out;
}

// Each box's top-left, by name.
std::map<std::string, std::pair<double, double>> boxPositions(guitest::App& app) {
    std::map<std::string, std::pair<double, double>> out;
    for (const guitest::DrawnItem& box : drawn(app, "box")) {
        out[box.text] = { box.x, box.y };
    }
    return out;
}

bool samePositions(const std::map<std::string, std::pair<double, double>>& a, const std::map<std::string, std::pair<double, double>>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (const auto& entry : a) {
        auto other = b.find(entry.first);
        if (other == b.end() || std::fabs(other->second.first - entry.second.first) > 1.0 ||
            std::fabs(other->second.second - entry.second.second) > 1.0) {
            return false;
        }
    }
    return true;
}

std::string positionsText(const std::map<std::string, std::pair<double, double>>& positions) {
    std::string out;
    for (const auto& entry : positions) {
        out += entry.first + "@" + std::to_string(static_cast<int>(entry.second.first)) + "," +
               std::to_string(static_cast<int>(entry.second.second)) + " ";
    }
    return out;
}

// No such view any more (find throws), or not shown.
bool gone(guitest::App& app, const std::string& name) {
    try {
        return !app.find(name).visible;
    } catch (const std::exception&) {
        return true;
    }
}

POINT pointIn(const guitest::DrawnItem& item, double fx, double fy) {
    return POINT{ static_cast<LONG>(item.x + item.w * fx), static_cast<LONG>(item.y + item.h * fy) };
}

const char* kShapes =
    "#pragma once\n"
    "#include <memory>\n"
    "#include <vector>\n"
    "#include <newui/controls.h>\n"
    "#include <newui/subview.h>\n"
    "class Shape {\n"
    "public:\n"
    "    virtual ~Shape() = default;\n"
    "    virtual double area() const = 0;\n"
    "protected:\n"
    "    int id_ = 0;\n"
    "private:\n"
    "    int secret_ = 0;\n"
    "};\n"
    "class Circle : public Shape {\n"
    "public:\n"
    "    double area() const override;\n"
    "private:\n"
    "    double radius_ = 1.0;\n"
    "};\n"
    "class Canvas : public newui::SubView {\n"
    "public:\n"
    "    Canvas();\n"
    "private:\n"
    "    std::vector<std::unique_ptr<Shape>> shapes_;\n"
    "    Circle* current_ = nullptr;\n"
    "    newui::Button* clear_ = nullptr;\n"
    "    int count_ = 0;\n"
    "};\n";

} // namespace

// Three classes and a newui component. A new diagram (File > New, Show in New Diagram) is an unsaved tab: no file until
// it is saved, and closed untouched it leaves nothing and asks nothing. Show in New Diagram draws the right edges; a field typed in the header adds a
// row and an edge with no box moved; a moved box and a folded band come back after close and reopen; a class whose id
// changed is found again by its qualified name, and a renamed one through Find by Name.
TEST(ClassDiagram, ThreeClassesAndAFrameworkComponent) {
    TempFolder folder("codetools_gui_classdiagram_");
    const fs::path newui = fs::path(CPPTOOLS_SOURCE_DIR) / "3rdparty/newui";
    folder.write("compile_flags.txt", "-xc++\n-std=c++17\n-DNOMINMAX\n-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH\n-I" +
                 (newui / "include").generic_string() + "\n-I" + (newui / "3rdparty/blend2d").generic_string() + "\n");
    folder.write("shapes.h", kShapes);
    folder.write("shapes.cpp",
        "#include \"shapes.h\"\n"
        "double Circle::area() const { return 3.14 * radius_ * radius_; }\n"
        "Canvas::Canvas() { clear_ = createOwned<newui::Button>(); }\n");
    const fs::path diagramFile = folder.project() / "Canvas.ctdiagram";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });

    // Symbols: Canvas's row, then Show in New Diagram from its context menu.
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return !rowWith(app, "class Canvas").text.empty(); }))
        << app.tree(kTree, 40).raw();
    const guitest::TreeRowInfo canvasRow = rowWith(app, "class Canvas");
    const POINT onCanvasRow{ static_cast<LONG>(canvasRow.x + canvasRow.w / 3), static_cast<LONG>(canvasRow.y + canvasRow.h / 2) };

    // File > New > Class Diagram, closed untouched: no question, no Untitled.ctdiagram.
    app.chooseSubmenuItem("menuBar", "File", "New", "Class Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !gone(app, kCanvas); }));
    EXPECT_FALSE(fs::exists(folder.project() / "Untitled.ctdiagram")) << "nothing written before a save";
    app.pressKey('W', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return gone(app, kCanvas); })) << app.messageBoxText();
    EXPECT_EQ(app.messageBoxText(), "") << "an untouched new diagram closes without asking";
    EXPECT_FALSE(fs::exists(folder.project() / "Untitled.ctdiagram"));

    // Show in New Diagram, closed untouched: the same.
    app.chooseContextMenuItem(onCanvasRow, "Show in New Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return drawn(app, "box").size() == 4; })) << describe(app);
    EXPECT_FALSE(fs::exists(diagramFile)) << "laid out, not written";
    app.pressKey('W', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return gone(app, kCanvas); })) << app.messageBoxText();
    EXPECT_EQ(app.messageBoxText(), "");
    EXPECT_FALSE(fs::exists(diagramFile));

    // Again, and saved: the file is written at the name it was given.
    app.chooseContextMenuItem(onCanvasRow, "Show in New Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return drawn(app, "box").size() == 4; })) << describe(app);
    EXPECT_FALSE(fs::exists(diagramFile));
    app.pressKey('S', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return fs::exists(diagramFile); })) << "written by the first save";
    EXPECT_EQ(readFile(diagramFile).find("view"), std::string::npos) << "zoom and scroll stay out of the shared file";
    std::printf("[ class diagram ]\n%s", describe(app).c_str());

    // The edges, by kind.
    const guitest::DrawnItem inherits = itemWith(app, "edge", "Circle -> Shape");
    EXPECT_EQ(inherits.detail.rfind("inherits", 0), 0u) << describe(app);
    const guitest::DrawnItem owns = itemWith(app, "edge", "Canvas -> Shape");
    EXPECT_NE(owns.detail.find("owns | owns *"), std::string::npos) << owns.detail;
    EXPECT_NE(owns.detail.find("shapes_"), std::string::npos) << owns.detail;
    const guitest::DrawnItem button = itemWith(app, "edge", "Canvas -> newui::Button");
    EXPECT_NE(button.detail.find("owns 0..1"), std::string::npos) << describe(app);
    EXPECT_NE(button.detail.find("clear_"), std::string::npos) << button.detail;
    EXPECT_FALSE(itemWith(app, "edge", "Canvas -> Circle").kind.empty()) << "current_ makes an edge too: " << describe(app);
    // The framework class is an external box: no members.
    const guitest::DrawnItem external = itemWith(app, "box", "newui::Button");
    EXPECT_EQ(external.detail, "outside the project");
    EXPECT_TRUE(external.muted);
    for (const guitest::DrawnItem& band : drawn(app, "band")) {
        EXPECT_NE(band.parent, "newui::Button");
    }
    // Private is open on the class it was made for, folded on the others; Shape is abstract.
    EXPECT_FALSE(itemWith(app, "band", "private", "Canvas").folded);
    EXPECT_TRUE(itemWith(app, "band", "private", "Shape").folded);
    EXPECT_EQ(itemWith(app, "box", "Shape").detail, "abstract");
    EXPECT_NE(app.property("diagramCount", "text").find("4 classes, 4 relationships"), std::string::npos)
        << app.property("diagramCount", "text");

    // A field typed into the header (not saved), with the explorer on Files: a row and an edge, no box moved.
    const auto before = boxPositions(app);
    app.clickSegment("explorerModes", 0);
    app.doubleClickRow(kTree, "shapes.h");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("count_") != std::string::npos; }));
    const std::string source = app.textOf("cppEditorText");
    const std::size_t at = source.find("int count_ = 0;");
    ASSERT_NE(at, std::string::npos);
    app.clickAt(app.textPoint("cppEditorText", at + std::string("int count_ = 0;").size()));
    app.key(VK_RETURN);
    app.type(L"Circle* other_ = nullptr;");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "row", "other_", "Canvas").kind.empty(); }))
        << describe(app) << app.textOf("cppEditorText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        for (const guitest::DrawnItem& edge : drawn(app, "edge")) {
            if (edge.text == "Canvas -> Circle" && edge.detail.find("other_") != std::string::npos) {
                return true;
            }
        }
        return false;
    })) << describe(app);
    EXPECT_TRUE(samePositions(before, boxPositions(app))) << positionsText(before) << "\n" << positionsText(boxPositions(app));

    // Back on the diagram: move Shape, fold Canvas's public band, save, close.
    app.doubleClickRow(kTree, "Canvas.ctdiagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find(kCanvas).visible; }));
    const guitest::DrawnItem shape = itemWith(app, "box", "Shape");
    const POINT grab{ static_cast<LONG>(shape.x + shape.w / 2), static_cast<LONG>(shape.y + 8) };   // its header
    app.drag(grab, POINT{ grab.x + 80, grab.y + 60 });
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return std::fabs(itemWith(app, "box", "Shape").x - (shape.x + 80)) <= 2.0; }))
        << shape.x << " -> " << itemWith(app, "box", "Shape").x;
    app.clickAt(pointIn(itemWith(app, "band", "public", "Canvas"), 0.5, 0.5));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return itemWith(app, "band", "public", "Canvas").folded; })) << describe(app);
    const auto moved = boxPositions(app);
    app.pressKey('S', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return readFile(diagramFile).find("\"public\"") != std::string::npos; }))
        << readFile(diagramFile);
    app.pressKey('W', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return gone(app, kCanvas); }));

    // Circle's id changed outside (as when a class becomes a template): its qualified name finds it again.
    std::string text = readFile(diagramFile);
    const std::size_t id = text.find("c:@S@Circle\"");
    ASSERT_NE(id, std::string::npos) << text;
    text.replace(id, std::string("c:@S@Circle").size(), "c:@S@CircleWas");
    std::ofstream(diagramFile, std::ios::binary) << text;

    // Reopened: positions and folded bands as they were, Circle in its place and found.
    app.doubleClickRow(kTree, "Canvas.ctdiagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return drawn(app, "box").size() == 4 && drawn(app, "band").size() > 0; }))
        << describe(app);
    EXPECT_TRUE(samePositions(moved, boxPositions(app))) << positionsText(moved) << "\n" << positionsText(boxPositions(app));
    EXPECT_TRUE(itemWith(app, "band", "public", "Canvas").folded) << describe(app);
    EXPECT_TRUE(itemWith(app, "band", "private", "Shape").folded);
    EXPECT_FALSE(itemWith(app, "box", "Circle").muted) << "found by name: " << describe(app);
    EXPECT_FALSE(itemWith(app, "edge", "Circle -> Shape").kind.empty());

    // A class renamed in the source: its box stays, greyed "not found"; Find by Name points it at the new class.
    const auto reopened = boxPositions(app);
    app.doubleClickRow(kTree, "shapes.h");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("class Circle") != std::string::npos; }));
    const std::size_t circle = app.textOf("cppEditorText").find("class Circle");
    app.doubleClickAt(app.textPoint("cppEditorText", circle + 8));   // the word Circle
    app.type(L"Disc");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return itemWith(app, "box", "Circle").detail == "not found"; }))
        << describe(app) << app.textOf("cppEditorText");
    EXPECT_TRUE(samePositions(reopened, boxPositions(app)));
    app.doubleClickRow(kTree, "Canvas.ctdiagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find(kCanvas).visible; }));
    app.chooseContextMenuItem(pointIn(itemWith(app, "box", "Circle"), 0.5, 0.3), "Find by Name...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("nameInput").visible; }));
    app.click("nameInput");
    app.key('A', true);
    app.type(L"Disc");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !itemWith(app, "box", "Disc").kind.empty(); })) << describe(app);
    EXPECT_FALSE(itemWith(app, "box", "Disc").muted);
    EXPECT_FALSE(itemWith(app, "edge", "Disc -> Shape").kind.empty()) << describe(app);
    const auto after = boxPositions(app);
    EXPECT_NEAR(after.at("Disc").first, reopened.at("Circle").first, 1.0);
    EXPECT_NEAR(after.at("Disc").second, reopened.at("Circle").second, 1.0);
    std::printf("[ class diagram ] after Find by Name:\n%s", describe(app).c_str());
}
