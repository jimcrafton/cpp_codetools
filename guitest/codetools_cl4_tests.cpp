// GUI test of CL-4 on the diagram (docs/class-view-plan.md, CL-4 exit test): "Has many (owned)" drawn from Canvas to
// Shape writes std::vector<std::unique_ptr<Shape>> shapes_; and the include, and the edge appears; owns -> shares on that
// field (its badge's menu) rewrites make_unique; path_ dragged from Canvas to Document (no field reaches it) asks for
// the relationship, adds it and rewrites path_'s uses as document_->path_; each undoes in one step. A tiny CMake
// project, configured for real first.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=Cl4Gui*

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

const char* kShape = "#pragma once\n\nnamespace app {\n\nclass Shape {\npublic:\n    virtual ~Shape() = default;\n};\n\n}  // namespace app\n";
const char* kDocument = "#pragma once\n\nnamespace app {\n\nclass Document {\npublic:\n    void open();\n};\n\n}  // namespace app\n";
const char* kDocumentCpp = "#include \"document.h\"\n\nnamespace app {\n\nvoid Document::open()\n{\n}\n\n}  // namespace app\n";
const char* kCanvas =
    "#pragma once\n#include <memory>\n#include <string>\n#include <vector>\n\nnamespace app {\n\nclass Canvas {\npublic:\n"
    "    void add();\n    void save();\n\nprivate:\n    std::string path_;\n};\n\n}  // namespace app\n";
// add() uses the field the test draws (an error until then).
const char* kCanvasCpp =
    "#include \"canvas.h\"\n\nnamespace app {\n\nvoid Canvas::add()\n{\n    shapes_.push_back(std::make_unique<Shape>());\n}\n\n"
    "void Canvas::save()\n{\n    path_.clear();\n}\n\n}  // namespace app\n";
const char* kCMake = "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(app STATIC\n    canvas.cpp\n    document.cpp)\n";
const char* kDiagram =
    "{\n  type: \"ClassDiagram\",\n  view: { zoom: 1, scrollX: 0, scrollY: 0 },\n  classes: [\n"
    "    { type: \"Class\", name: \"app::Canvas\", id: \"c:@N@app@S@Canvas\", x: 40, y: 40 },\n"
    "    { type: \"Class\", name: \"app::Shape\", id: \"c:@N@app@S@Shape\", x: 420, y: 40 },\n"
    "    { type: \"Class\", name: \"app::Document\", id: \"c:@N@app@S@Document\", x: 420, y: 280 },\n"
    "  ],\n}\n";

class Cl4Project {
public:
    Cl4Project() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_cl4_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", kCMake);
        write("shape.h", kShape);
        write("document.h", kDocument);
        write("document.cpp", kDocumentCpp);
        write("canvas.h", kCanvas);
        write("canvas.cpp", kCanvasCpp);
        write("Classes.ctdiagram", kDiagram);
        write("compile_flags.txt", "-xc++\n-std=c++17\n");
        const fs::path query = project() / "out" / "ninja-debug" / ".cmake" / "api" / "v1" / "query";
        fs::create_directories(query);
        std::ofstream(query / "codemodel-v2");
        const std::string command = "cmd /c \"\"C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat\" >nul 2>nul && cd /d \"" +
                                    project().string() + "\" && cmake --preset ninja-debug >nul 2>nul\"";
        configured_ = std::system(command.c_str()) == 0;
    }
    ~Cl4Project() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    bool configured() const { return configured_; }
    fs::path project() const { return root_ / "project"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::vector<std::string> arguments() const { return { project().string(), "--session", (root_ / "session.json5").string(), "--no-mcp" }; }

private:
    fs::path root_;
    bool configured_ = false;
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

std::string unquoted(const std::string& value) {
    return value.size() >= 2 && value.front() == '"' && value.back() == '"' ? value.substr(1, value.size() - 2) : value;
}

const char* kTree = "explorerTree";
const char* kCanvasView = "diagramCanvas";

std::string describe(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items(kCanvasView)) {
        out += "  " + item.kind + ": " + item.text + (item.detail.empty() ? "" : " [" + item.detail + "]") +
               (item.parent.empty() ? "" : " in " + item.parent) + "\n";
    }
    return out;
}

guitest::DrawnItem itemWith(guitest::App& app, const std::string& kind, const std::string& text, const std::string& detail = std::string(),
                            const std::string& parent = std::string()) {
    for (const guitest::DrawnItem& item : app.items(kCanvasView)) {
        if (item.kind == kind && (text.empty() || item.text == text) && (detail.empty() || item.detail.find(detail) != std::string::npos) &&
            (parent.empty() || item.parent == parent)) {
            return item;
        }
    }
    return guitest::DrawnItem();
}

std::string status(guitest::App& app) {
    std::string out = unquoted(app.property("statusMessage", "text"));
    try {
        if (app.find("inlineEditError").visible) {
            out += "\nin-place editor: " + unquoted(app.property("inlineEditError", "text"));
        }
    } catch (const std::exception&) {
    }
    return out + "\n" + app.messageBoxText() + "\n";
}

bool shown(guitest::App& app, const std::string& name) {
    return app.find(name).visible;
}

void showTab(guitest::App& app, const std::string& name) {
    auto isShown = [&]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.selected && tab.text.rfind(name, 0) == 0) {
                return true;
            }
        }
        return false;
    };
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.text.rfind(name, 0) == 0 && !isShown()) {
            app.clickAt(tab.center());
        }
    }
    if (!waitFor(std::chrono::seconds(5), isShown)) {
        throw std::runtime_error("tab " + name + " not shown");
    }
}

bool hasTab(guitest::App& app, const std::string& name) {
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.text.rfind(name, 0) == 0) {
            return true;
        }
    }
    return false;
}

// A file's text as its tab has it (the disk's while no edit has opened it), then back to the diagram.
std::string textNow(guitest::App& app, const Cl4Project& project, const std::string& name) {
    if (!hasTab(app, name)) {
        std::ifstream in(project.project() / name, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }
    showTab(app, name);
    const std::string text = app.textOf("cppEditorText");
    showTab(app, "Classes.ctdiagram");
    return text;
}

void focusCanvas(guitest::App& app) {
    const guitest::ScreenRect canvas = app.find(kCanvasView);
    app.clickAt(POINT{ static_cast<LONG>(canvas.x + canvas.w - 12), static_cast<LONG>(canvas.y + canvas.h - 12) });
}

POINT centre(const guitest::DrawnItem& item) {
    return POINT{ static_cast<LONG>(item.x + item.w / 2), static_cast<LONG>(item.y + item.h / 2) };
}

struct Texts {
    std::string canvasH;
    std::string canvasCpp;
    std::string documentH;
    bool operator==(const Texts& o) const { return canvasH == o.canvasH && canvasCpp == o.canvasCpp && documentH == o.documentH; }
};

Texts textsNow(guitest::App& app, const Cl4Project& project) {
    return Texts{ textNow(app, project, "canvas.h"), textNow(app, project, "canvas.cpp"), textNow(app, project, "document.h") };
}

}  // namespace

TEST(Cl4Gui, DrawARelationshipChangeItsOwnershipMoveAMemberAndUndoEach) {
    Cl4Project project;
    ASSERT_TRUE(project.configured()) << "cmake --preset ninja-debug failed";
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { app.findRow(kTree, "namespace app"); return true; })) << app.tree(kTree, 40).raw();
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow(kTree, "Classes.ctdiagram"); return true; })) << app.tree(kTree, 40).raw();
    app.doubleClickRow(kTree, "Classes.ctdiagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        return !itemWith(app, "row", "path_").kind.empty() && !itemWith(app, "box", "app::Document").kind.empty() &&
               !itemWith(app, "box", "app::Shape").kind.empty();
    })) << describe(app);
    std::vector<Texts> steps{ Texts{ kCanvas, kCanvasCpp, kDocument } };

    // Draw: from just outside Canvas's right edge to Shape. The chooser at the drop; Has many (owned); the name as offered.
    {
        const guitest::DrawnItem canvas = itemWith(app, "box", "app::Canvas");
        const guitest::DrawnItem shape = itemWith(app, "box", "app::Shape");
        app.drag(POINT{ static_cast<LONG>(canvas.x + canvas.w + 3), static_cast<LONG>(canvas.y + 30) }, centre(shape), false, false);
    }
    app.choosePopupItem("Has many (owned)");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); })) << status(app);
    EXPECT_EQ(app.textOf("inlineEditText"), "shapes_");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        return textNow(app, project, "canvas.h").find("    std::vector<std::unique_ptr<Shape>> shapes_;\n") != std::string::npos;
    })) << status(app) << textNow(app, project, "canvas.h");
    EXPECT_NE(textNow(app, project, "canvas.h").find("#include \"shape.h\"\n"), std::string::npos) << textNow(app, project, "canvas.h");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "edge", "app::Canvas -> app::Shape", "shapes_").kind.empty(); }))
        << "the edge appears once the index reads the header\n" << describe(app);
    steps.push_back(textsNow(app, project));

    // owns -> shares from the field's badge (on its edge): make_unique becomes make_shared where it is made.
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !itemWith(app, "spot", "badge", "", "app::Canvas").kind.empty(); })) << describe(app);
    app.clickAt(centre(itemWith(app, "spot", "badge", "", "app::Canvas")), true, false);
    app.choosePopupItem("Shares");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        return textNow(app, project, "canvas.cpp").find("shapes_.push_back(std::make_shared<Shape>());") != std::string::npos;
    })) << status(app) << textNow(app, project, "canvas.cpp") << textNow(app, project, "canvas.h");
    EXPECT_NE(textNow(app, project, "canvas.h").find("    std::vector<std::shared_ptr<Shape>> shapes_;\n"), std::string::npos);
    steps.push_back(textsNow(app, project));

    // path_ dropped on Document: no field reaches it, so the second step asks for the relationship.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "path_").kind.empty(); })) << describe(app);
    {
        const guitest::DrawnItem path = itemWith(app, "row", "path_");
        const guitest::DrawnItem document = itemWith(app, "box", "app::Document");
        app.drag(POINT{ static_cast<LONG>(path.x + 30), static_cast<LONG>(path.y + path.h / 2) }, centre(document), false, false);
    }
    app.choosePopupItem("Move to Document...", false);
    app.choosePopupItem("Owns (unique_ptr)");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        return textNow(app, project, "canvas.cpp").find("    document_->path_.clear();\n") != std::string::npos;
    })) << status(app) << textNow(app, project, "canvas.cpp");
    {
        const Texts now = textsNow(app, project);
        EXPECT_NE(now.canvasH.find("    std::unique_ptr<Document> document_;\n"), std::string::npos) << now.canvasH;
        EXPECT_EQ(now.canvasH.find("std::string path_;"), std::string::npos) << now.canvasH;
        EXPECT_NE(now.canvasH.find("#include \"document.h\"\n"), std::string::npos) << now.canvasH;
        EXPECT_NE(now.documentH.find("    std::string path_;\n"), std::string::npos) << now.documentH;
        steps.push_back(now);
    }

    // Ctrl+Z on the diagram: each edit back in one step.
    for (std::size_t i = steps.size() - 1; i > 0; --i) {
        focusCanvas(app);
        app.key('Z', true);
        const Texts wanted = steps[i - 1];
        EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return textsNow(app, project) == wanted; }))
            << "step " << i << ":\n" << textsNow(app, project).canvasH << "\n" << textsNow(app, project).canvasCpp;
    }
}

TEST(Cl4Gui, ThePlusAtTheCanvasCornerStartsAddClass) {
    Cl4Project project;
    ASSERT_TRUE(project.configured()) << "cmake --preset ninja-debug failed";
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { app.findRow(kTree, "namespace app"); return true; })) << app.tree(kTree, 40).raw();
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow(kTree, "Classes.ctdiagram"); return true; })) << app.tree(kTree, 40).raw();
    app.doubleClickRow(kTree, "Classes.ctdiagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "button", "add class").kind.empty(); })) << describe(app);
    app.clickAt(centre(itemWith(app, "button", "add class")));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !itemWith(app, "draft", "").kind.empty() && shown(app, "inlineEditText"); }))
        << describe(app);
    EXPECT_EQ(app.textOf("inlineEditText"), "NewClass");
    // Never named: Escape takes it away and writes nothing.
    app.key(VK_ESCAPE);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return itemWith(app, "draft", "").kind.empty(); })) << describe(app);
    EXPECT_FALSE(hasTab(app, "new_class.h"));
}
