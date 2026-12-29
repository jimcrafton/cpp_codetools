// C++ names colored by meaning, Ctrl+click, Switch Header/Source and the light bulbs (docs/feature-roadmap.md rows 20, 26 and 28).
// All need the mouse and keyboard. Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=Meanings*:Links*:HeaderSource*:Bulbs*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class Folder {
public:
    // `editor` and `appearance`: what is in those settings.
    explicit Folder(const std::string& editor = {}, const std::string& appearance = {}) {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_editing_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("compile_flags.txt", "-xc++\n-std=c++17\n");
        std::ofstream(root_ / "settings.json5", std::ios::binary)
            << "{ mcp: { policy: \"standard\" }, editor: { " << editor << " }, appearance: { " << appearance << " } }";
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    void write(const std::string& name, const std::string& text) const {
        fs::create_directories((project() / name).parent_path());
        std::ofstream(project() / name, std::ios::binary) << text;
    }
    std::vector<std::string> arguments() const {
        return { project().string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp" };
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
        ::Sleep(50);
    }
    return false;
}

const char* const kText = "cppEditorText";

bool has(const std::string& all, const std::string& part) { return all.find(part) != std::string::npos; }

bool shows(guitest::App& app, const std::string& part) {
    return waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf(kText), part); });
}

void open(guitest::App& app, const std::string& name, const std::string& part) {
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.findRow("explorerTree", name).text.empty(); }));
    app.doubleClickRow("explorerTree", name);
    ASSERT_TRUE(shows(app, part)) << name;
    app.clickAt(app.textPoint(kText, 1));
}

// The names of the styles over exactly this stretch of the text.
std::string stylesAt(guitest::App& app, std::size_t start, std::size_t length) {
    std::string out;
    const guitest::Reply styles = app.textStyles(kText);
    for (const guitest::Reply& range : styles.objects("ranges")) {
        if (range.number("start") == static_cast<double>(start) && range.number("length") == static_cast<double>(length)) {
            out += range.text("style") + " ";
        }
    }
    return out;
}

// The pointer the screen shows now.
bool handShown() {
    CURSORINFO info{};
    info.cbSize = sizeof(info);
    return ::GetCursorInfo(&info) != FALSE && info.hCursor == ::LoadCursor(nullptr, IDC_HAND);
}

// Holds Ctrl while it lives, whatever the test does.
class CtrlHeld {
public:
    CtrlHeld() { send(0); }
    ~CtrlHeld() { send(KEYEVENTF_KEYUP); }

private:
    static void send(DWORD flags) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = VK_CONTROL;
        input.ki.dwFlags = flags;
        ::SendInput(1, &input, sizeof(input));
    }
};

const std::string kShape =
    "#define TWICE(x) ((x) * 2)\n"
    "struct Shape {\n"
    "    int width = 1;\n"
    "    int area(int scale) const { return TWICE(width) * scale; }\n"
    "};\n"
    "int main() { Shape one; return one.area(3); }\n";

const char* const kColors =
    "cpp: { dark: { semanticMethod: \"#112233\", semanticField: \"#223344\", semanticParameter: \"#334455\", semanticMacro: \"#445566\" },"
    " light: { semanticMethod: \"#112233\", semanticField: \"#223344\", semanticParameter: \"#334455\", semanticMacro: \"#445566\" } }";

}  // namespace

TEST(MeaningsGui, NamesGetTheirColorsAndAnEditDropsTheOnesItTouches) {
    const Folder folder({}, kColors);
    folder.write("a.cpp", kShape);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "struct Shape");
    const std::size_t method = kShape.find("one.area") + 4;
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(stylesAt(app, method, 4), "semantic"); })) << app.textStyles(kText).raw();
    const std::string ofMethod = stylesAt(app, method, 4);
    const std::string ofField = stylesAt(app, kShape.find("TWICE(width") + 6, 5);
    const std::string ofParameter = stylesAt(app, kShape.find("* scale") + 2, 5);
    const std::string ofMacro = stylesAt(app, kShape.find("TWICE(width"), 5);
    EXPECT_TRUE(has(ofField, "semantic")) << ofField;
    EXPECT_TRUE(has(ofParameter, "semantic")) << ofParameter;
    EXPECT_TRUE(has(ofMacro, "semantic")) << ofMacro;
    EXPECT_NE(ofMethod, ofField);
    EXPECT_NE(ofField, ofParameter);
    EXPECT_NE(ofParameter, ofMacro);
    EXPECT_FALSE(has(stylesAt(app, kShape.find("one;"), 3), "semantic")) << "no color set for locals";

    // Another letter makes another name: it isn't a method any more, and the next parse says so too.
    app.clickAt(app.textPoint(kText, method + 2));
    app.type(L"q");
    EXPECT_FALSE(has(stylesAt(app, method, 5), "semantic")) << "dropped with the edit, not stretched";
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(stylesAt(app, method, 4), "semantic"); })) << "back after a parse";
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

TEST(MeaningsGui, TheOptionTurnsThemOff) {
    const Folder folder("semanticHighlighting: false", kColors);
    folder.write("a.cpp", kShape + "int broken = 1\n;int x = nothing;\n");
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "struct Shape");
    // The parse that would have named them is done once its squiggle shows.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(app.textStyles(kText).raw(), "\"problem\""); }));
    EXPECT_FALSE(has(app.textStyles(kText).raw(), ".semantic"));
    ASSERT_TRUE(app.closeWindow());
}

// bob's front end says what its names are; no color is set here: the built-in ones.
TEST(MeaningsGui, BobNamesHaveThemTooAndFollowTheModuleTheyComeFrom) {
    const Folder folder;
    const std::string shape = "module shapes, 1.0.0\n{\n    interface {\n        class Shape { public { width: int32 := 1; } }\n    }\n}\n";
    const std::string use = "program use, 1.0.0\nimport shapes, 1.0;\n{\n    msg twice: (scale: int32) -> int32 {\n        one: Shape;\n"
                            "        return one.width * scale;\n    }\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
    folder.write("bob.json5", "{ targets: [{ name: \"use\", main: \"use.bob\" }] }\n");
    folder.write("shapes.bob", shape);
    folder.write("use.bob", use);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.bob", "program use");
    const std::size_t field = use.find("one.width") + 4;
    const std::size_t parameter = use.find("* scale") + 2;
    if (!waitFor(std::chrono::seconds(20), [&]() { return has(stylesAt(app, parameter, 5), "semanticParameter"); })) {
        FAIL() << app.textStyles(kText).raw();
    }
    EXPECT_TRUE(has(stylesAt(app, field, 5), "semanticField")) << app.textStyles(kText).raw();
    EXPECT_FALSE(has(stylesAt(app, use.find("one.width"), 3), "semantic")) << "no color set for locals";

    // A syntax error on another line leaves these; so does what is typed there.
    app.clickAt(app.textPoint(kText, use.find("return 0") + 8));
    app.type(L" (");
    ::Sleep(2000);
    EXPECT_TRUE(has(stylesAt(app, parameter, 5), "semanticParameter")) << app.textStyles(kText).raw();
    app.key('Z', true);
    app.key('Z', true);

    // The module's field gets another name, in its own tab: here it is no field any more, without an edit.
    open(app, "shapes.bob", "module shapes");
    app.clickAt(app.textPoint(kText, shape.find("width") + 5));
    app.type(L"s");
    app.key('S', true);
    open(app, "use.bob", "program use");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !has(stylesAt(app, field, 5), "semantic"); })) << app.textStyles(kText).raw();
    EXPECT_TRUE(has(stylesAt(app, parameter, 5), "semanticParameter"));
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

TEST(MeaningsGui, TheOptionTurnsThemOffInBobToo) {
    const Folder folder("semanticHighlighting: false");
    folder.write("a.bob", "program a, 1.0.0\n{\n    msg twice: (scale: int32) -> int32 { return scale * missing; }\n}\n");
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.bob", "program a");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(app.textStyles(kText).raw(), "problem"); }));
    ::Sleep(1000);
    EXPECT_FALSE(has(app.textStyles(kText).raw(), "semanticParameter"));
    ASSERT_TRUE(app.closeWindow());
}

TEST(LinksGui, CtrlOverANameWithADefinitionUnderlinesItAndAClickGoesThere) {
    const Folder folder;
    folder.write("shape.h", "#pragma once\nstruct Shape {\n    int area() const;\n};\n");
    const std::string use = "#include \"shape.h\"\n// a comment\nint twice(const Shape& s) { return s.area() * 2; }\n";
    folder.write("use.cpp", use);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "int twice");
    const auto underlined = [&](const std::string& name) { return has(stylesAt(app, use.find(name), name.size()), "link "); };

    app.hoverText(kText, use.find("area") + 1);
    EXPECT_FALSE(underlined("area")) << "not without Ctrl";
    {
        const CtrlHeld ctrl;   // pressed with the pointer resting on it
        EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return underlined("area"); })) << app.textStyles(kText).raw();
        EXPECT_TRUE(waitFor(std::chrono::seconds(2), handShown));
        app.hoverText(kText, use.find("return") + 2);   // a keyword
        EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !underlined("area"); }));
        ::Sleep(1000);   // its answer, were there one
        EXPECT_FALSE(has(app.textStyles(kText).raw(), "\"link\""));
        EXPECT_FALSE(handShown());
        app.hoverText(kText, use.find("comment") + 2);
        ::Sleep(1000);
        EXPECT_FALSE(has(app.textStyles(kText).raw(), "\"link\""));
        app.hoverText(kText, use.find("shape.h") + 2);
        EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return underlined("\"shape.h\""); }));
    }
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !has(app.textStyles(kText).raw(), "\"link\""); })) << "Ctrl let go";

    // In a selection too.
    app.clickAt(app.textPoint(kText, use.find("area")));
    app.key('A', true);
    app.modifiedClickAt(app.textPoint(kText, use.find("area") + 2), true, false, false);
    ASSERT_TRUE(shows(app, "#pragma once"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.caret(kText).number("line") == 3; })) << app.caret(kText).raw();

    open(app, "use.cpp", "int twice");
    app.modifiedClickAt(app.textPoint(kText, use.find("shape.h") + 3), true, false, false);
    EXPECT_TRUE(shows(app, "#pragma once"));
    ASSERT_TRUE(app.closeWindow());
}

TEST(HeaderSourceGui, AltOSwitchesBothWaysAndAsksWhenThereAreTwo) {
    const Folder folder;
    folder.write("shape.hpp", "#pragma once\nint area();\n");
    folder.write("shape.cpp", "#include \"shape.hpp\"\nint area() { return 1; }\n");
    folder.write("both.h", "int first();\nint second();\n");
    folder.write("one/both.cpp", "int first() { return 1; }\n");
    folder.write("two/both.cpp", "int second() { return 2; }\n");
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "shape.cpp", "return 1");
    app.key('O', false, false, true);
    ASSERT_TRUE(shows(app, "#pragma once")) << app.property("statusMessage", "text") << app.textOf(kText) << (app.popupOpen() ? " a popup" : "");
    app.key('O', false, false, true);
    ASSERT_TRUE(shows(app, "int area() { return 1; }"));

    open(app, "both.h", "int second();");
    app.key('O', false, false, true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.popupOpen(); })) << "a pick";
    app.type(L"two");
    app.key(VK_RETURN);
    EXPECT_TRUE(shows(app, "return 2;"));
    ASSERT_TRUE(app.closeWindow());
}

TEST(BulbsGui, EveryLineOnTheScreenWithAFixHasOne) {
    const Folder folder;
    const std::string source = "struct Box { int length; int f(); int g(); };\nint Box::f() { return lenght; }\n\nint Box::g() { return lenght; }\n";
    folder.write("a.cpp", source);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    app.chooseMenuItem("menuBar", "View", "Problems");
    open(app, "a.cpp", "struct Box");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.table("problemsTable").number("rowCount") == 2; }));
    // The caret stays on line 1; the bulb of line 4 opens that line's fixes.
    const guitest::ScreenRect editor = app.find(kText);
    const POINT line = app.textPoint(kText, source.find("int Box::g"));
    app.clickAt(POINT{ static_cast<LONG>(editor.x + 8), line.y }, true, false);
    app.choosePopupItem("Replace 'lenght' with 'length'");
    std::string fixed = source;
    fixed.replace(fixed.rfind("lenght"), 6, "length");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf(kText) == fixed; })) << app.textOf(kText);
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

TEST(MeaningsGui, FieldsParametersMacrosAndNamespacesHaveAColorBuiltIn) {
    const Folder folder;
    const std::string text = "namespace shop { int count; }\n" + kShape;
    folder.write("a.cpp", text);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "struct Shape");
    const std::size_t use = text.find("TWICE(width");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(stylesAt(app, use, 5), "semanticMacro"); })) << app.textStyles(kText).raw();
    EXPECT_TRUE(has(stylesAt(app, use + 6, 5), "semanticField"));
    EXPECT_TRUE(has(stylesAt(app, text.find("* scale") + 2, 5), "semanticParameter"));
    EXPECT_TRUE(has(stylesAt(app, text.find("shop"), 4), "semanticNamespace"));
    EXPECT_FALSE(has(stylesAt(app, text.find("one.area") + 4, 4), "semantic")) << "the lexer's";
    ASSERT_TRUE(app.closeWindow());
}
