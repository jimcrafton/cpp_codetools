// GUI test of bob editing (docs/ide-bob-plan.md, B-1): one of bob's own test programs opens highlighted, folded and
// outlined (the breadcrumb and its outline menu), and Ctrl+/, Enter and a typed } work on it.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class TempFolder {
public:
    TempFolder() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_bob_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "bobproject"; }
    fs::path session() const { return root_ / "session.json5"; }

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

std::wstring wide(const std::string& utf8) {
    std::wstring out(static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0)), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

std::wstring editorText(guitest::App& app) { return wide(app.textOf("cppEditorText")); }

// The style of the range covering `offset` (UTF-16, as the control counts), or "".
std::string styleAt(const guitest::Reply& styles, std::size_t offset) {
    std::string style;
    for (const guitest::Reply& range : styles.objects("ranges")) {
        const auto start = static_cast<std::size_t>(range.number("start"));
        if (start <= offset && offset < start + static_cast<std::size_t>(range.number("length"))) {
            style = range.text("style");
        }
    }
    return style;
}

bool hasFoldAt(const guitest::Reply& styles, std::size_t start) {
    for (const guitest::Reply& fold : styles.objects("folds")) {
        if (static_cast<std::size_t>(fold.number("start")) == start) {
            return true;
        }
    }
    return false;
}

int caretLine(guitest::App& app) { return static_cast<int>(app.caret("cppEditorText").number("line")); }

// 1-based line of an offset in `text`.
int lineOf(const std::wstring& text, std::size_t offset) {
    int line = 1;
    for (std::size_t i = 0; i < offset && i < text.size(); ++i) {
        line += text[i] == L'\n' ? 1 : 0;
    }
    return line;
}

}  // namespace

TEST(CodetoolsBobGui, ABobProgramIsHighlightedFoldedAndOutlinedAndTypingKeepsItsShape) {
    const fs::path program = fs::path(BOB_TEST_ROOT) / "tests" / "programs" / "run" / "setters.bob";
    if (!fs::exists(program)) {
        GTEST_SKIP() << "no bob checkout at " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    fs::copy_file(program, folder.project() / "setters.bob");
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });

    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "setters.bob"); return true; }));
    app.doubleClickRow("explorerTree", "setters.bob");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return editorText(app).find(L"program setters") != std::wstring::npos; }));
    const std::wstring text = editorText(app);

    // Highlighted: the colors pass has landed once `class` is a keyword.
    const std::size_t classAt = text.find(L"class Framed");
    ASSERT_NE(classAt, std::wstring::npos);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return styleAt(app.textStyles("cppEditorText"), classAt) == "keyword"; }));
    const guitest::Reply styles = app.textStyles("cppEditorText");
    EXPECT_EQ(styleAt(styles, text.find(L"# expect-exit")), "comment");
    EXPECT_EQ(styleAt(styles, text.find(L"program")), "keyword");
    // bob says what this one is, a moment after the lexer's colors.
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        return styleAt(app.textStyles("cppEditorText"), text.find(L"setters,")) == "semanticNamespace";
    }));
    EXPECT_EQ(styleAt(styles, text.find(L"0.1.0")), "number");
    EXPECT_EQ(styleAt(styles, text.find(L"@[protocol]")), "preprocessor");
    EXPECT_EQ(styleAt(styles, text.find(L"protocol]")), "preprocessor");
    EXPECT_EQ(styleAt(styles, text.find(L"Framed {")), "type");
    EXPECT_EQ(styleAt(styles, text.find(L"frame -> string")), "function");
    EXPECT_EQ(styleAt(styles, text.find(L"string;")), "type");
    EXPECT_EQ(styleAt(styles, text.find(L"implements Framed")), "keyword");
    EXPECT_EQ(styleAt(styles, text.find(L"\"\";")), "string");
    EXPECT_EQ(styleAt(styles, text.find(L"return raw")), "keyword");
    EXPECT_EQ(styleAt(styles, text.find(L"to: (s: string)") ), "function");

    // Folded: each multi-line { } block, and the run of comment lines at the top.
    // They come a moment after the colors.
    const std::size_t classBody = classAt + std::wstring(L"class Framed {").size();
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return hasFoldAt(app.textStyles("cppEditorText"), classBody); }));
    const guitest::Reply folded = app.textStyles("cppEditorText");
    EXPECT_TRUE(hasFoldAt(folded, text.find_first_of(L"\r\n")));   // the end of the first comment line
    EXPECT_FALSE(hasFoldAt(folded, text.find(L"public { frame") + std::wstring(L"public {").size())) << "a block on one line";

    // Outlined: the breadcrumb follows the caret.
    const std::size_t fieldAt = text.find(L"frame: string := \"\"");
    app.clickAt(app.textPoint("cppEditorText", fieldAt + 2));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.property("cppEditorBreadcrumb", "text").find("setters > Box > public > frame") != std::string::npos;
    })) << app.property("cppEditorBreadcrumb", "text");

    // Its menu lists the outline; an entry goes to its line.
    std::vector<std::string> entries;
    for (const guitest::MenuEntry& entry : app.openPopupBy("cppEditorBreadcrumb")) {
        entries.push_back(entry.text);
    }
    auto listed = [&](const std::string& needle) {
        for (const std::string& e : entries) {
            if (e == needle) {
                return true;
            }
        }
        return false;
    };
    EXPECT_TRUE(listed("unit setters")) << entries.size();
    EXPECT_TRUE(listed("    protocol Framed"));
    EXPECT_TRUE(listed("        msg frame:="));
    EXPECT_TRUE(listed("    class Counter"));
    EXPECT_TRUE(listed("        msg count:="));
    EXPECT_TRUE(listed("    msg set:to:"));
    app.choosePopupItem("    class Counter");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return caretLine(app) == lineOf(text, text.find(L"class Counter")); }))
        << caretLine(app);

    // Ctrl+/ comments the caret's line with #, and again takes it off.
    const std::size_t bodyAt = text.find(L"count := n;");
    app.clickAt(app.textPoint("cppEditorText", bodyAt + 3));
    app.key(VK_OEM_2, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"            # count := n;") != std::wstring::npos; }));
    app.key(VK_OEM_2, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app) == text; })) << "back as it was";

    // Enter keeps the indent (and the file's CRLF) and adds one after {; a typed } lines up with its {.
    const std::wstring br = text.find(L"\r\n") != std::wstring::npos ? L"\r\n" : L"\n";
    app.key(VK_END);
    app.key(VK_RETURN);
    app.type(L"if n > 9 {");
    app.key(VK_RETURN);
    app.type(L"n := 9;");
    app.key(VK_RETURN);
    app.type(L"}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        return editorText(app).find(L"            count := n;" + br + L"            if n > 9 {" + br + L"                n := 9;" + br +
                                    L"            }" + br) != std::wstring::npos;
    })) << app.textOf("cppEditorText").substr(0, 2000);

    app.key('S', true);   // saved, so closing does not ask
    ASSERT_TRUE(app.closeWindow());
}

// B-2's exit test: a bob project made here (a module and a program importing it, with bob.json5), built with the real bobc.
// An error in the module fails the build before the program; its problem opens the line; fixed with keys, the build compiles
// the module first, then the program, and Ctrl+F5 shows what it prints.
TEST(CodetoolsBobGui, ABobProjectBuildsModulesFirstShowsItsProblemsAndRuns) {
    fs::path bobc;
    for (const char* build : { "x64-release", "x64-debug" }) {
        const fs::path candidate = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        if (bobc.empty() && fs::exists(candidate)) {
            bobc = candidate;
        }
    }
    if (bobc.empty()) {
        GTEST_SKIP() << "no built bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    const auto write = [&](const std::string& name, const std::string& text) {
        fs::create_directories((folder.project() / name).parent_path());
        std::ofstream(folder.project() / name, std::ios::binary) << text;
    };
    write("bob.json5", "{\n  bobc: \"" + bobc.generic_string() + "\",\n  modules: [\"lib\"],\n  targets: [{ name: \"hello\", main: \"hello.bob\" }],\n}\n");
    write("lib/greet.bob", "module greet, 1.0.0\n{\n    interface {\n        msg twice: (n: int64) -> int64 { return n * tw0; }\n    }\n}\n");
    write("hello.bob", "program hello, 0.1.0\nimport greet, 1.0;\n{\n    msg main: (args: array) -> int32 {\n"
                       "        Console printLine: \"twice 21 is \" + (greet twice: 21) printString;\n        return 0;\n    }\n}\n");
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("buildPreset").find("debug") != std::string::npos; }))
        << "the profiles are the choices: " << app.textOf("buildPreset");

    app.key('B', true, true);   // Ctrl+Shift+B
    ASSERT_TRUE(waitFor(std::chrono::minutes(2), [&]() { return app.property("buildStatus", "text").find("failed") != std::string::npos; }))
        << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    const std::string failedOutput = app.textOf("buildOutput");
    EXPECT_NE(failedOutput.find("greet.lib"), std::string::npos) << failedOutput;
    EXPECT_EQ(failedOutput.find("hello.exe"), std::string::npos) << "the program waits for its module:\n" << failedOutput;
    guitest::Reply problems = app.table("problemsTable");
    ASSERT_EQ(1, static_cast<int>(problems.number("rowCount"))) << problems.raw();
    const std::string row = problems.objects("rows").front().text("text");
    EXPECT_NE(row.find("sema.undeclared"), std::string::npos) << row;
    EXPECT_NE(row.find("undeclared identifier 'tw0'"), std::string::npos) << "the code is not left in the message: " << row;
    EXPECT_EQ(row.find("[sema.undeclared]"), std::string::npos) << row;
    EXPECT_NE(row.find("greet.bob"), std::string::npos) << row;

    // The problem opens the module at the error: line 4, on tw0.
    app.clickTableRow("problemsTable", "sema.undeclared");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("module greet") != std::string::npos; }));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return static_cast<int>(app.caret("cppEditorText").number("line")) == 4; }))
        << "caret line " << app.caret("cppEditorText").number("line");
    app.click("cppEditorText");   // focus (the click moves the caret): to line 4 again
    app.key(VK_HOME, true);
    for (int i = 1; i < 4; ++i) {
        app.key(VK_DOWN);
    }
    app.key(VK_END);
    for (int i = 0; i < 3; ++i) {   // the line ends "* tw0; }": to just after tw0
        app.key(VK_LEFT);
    }
    app.key(VK_BACK);
    app.key(VK_BACK);
    app.key(VK_BACK);
    app.type(L"2");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("return n * 2; }") != std::string::npos; }))
        << app.textOf("cppEditorText");

    app.key('B', true, true);   // saves, then builds
    ASSERT_TRUE(waitFor(std::chrono::minutes(2), [&]() { return app.property("buildStatus", "text").find("succeeded") != std::string::npos; }))
        << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    const std::string output = app.textOf("buildOutput");
    const std::size_t module = output.find("greet.lib");
    const std::size_t program = output.find("hello.exe");
    ASSERT_NE(module, std::string::npos) << output;
    ASSERT_NE(program, std::string::npos) << output;
    EXPECT_LT(module, program) << "modules first:\n" << output;
    // bob's live rows for greet.bob follow the typing a poll later, so they can still be there as the build ends.
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.table("problemsTable").number("rowCount") == 0; }))
        << app.table("problemsTable").raw();
    EXPECT_TRUE(fs::exists(folder.project() / "out" / "debug" / "greet.bobi"));

    app.key(VK_F5, true);   // Ctrl+F5: up to date, then runs
    ASSERT_TRUE(waitFor(std::chrono::minutes(1), [&]() { return app.textOf("programText").find("exited with code 0") != std::string::npos; }))
        << app.textOf("programText") << "\n" << app.textOf("outputText");
    EXPECT_NE(app.textOf("programText").find("twice 21 is 42"), std::string::npos) << app.textOf("programText");
    EXPECT_NE(app.textOf("buildOutput").find("Everything is up to date."), std::string::npos) << app.textOf("buildOutput");
}

// A folder of bob files without bob.json5: the build area says so, and "Create bob.json5" opens a draft, unsaved.
TEST(CodetoolsBobGui, CreateBobJson5DraftsOneAsAnUnsavedTab) {
    TempFolder folder;
    std::ofstream(folder.project() / "hello.bob", std::ios::binary) << "program hello, 0.1.0\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    app.chooseMenuItem("menuBar", "View", "Build");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("buildCreateBobButton").visible; }));
    EXPECT_NE(app.property("buildStatus", "text").find("no bob.json5"), std::string::npos) << app.property("buildStatus", "text");
    app.click("buildCreateBobButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText").find("name: \"hello\", main: \"hello.bob\"") != std::string::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_FALSE(fs::exists(folder.project() / "bob.json5")) << "nothing written until it is saved";
    app.key('S', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return fs::exists(folder.project() / "bob.json5"); }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("buildCreateBobButton").visible; })) << "saved: a bob project now";
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("buildPreset").find("debug") != std::string::npos; }));
}

// The bob checkout's bobc; empty when there is none. The IDE's own bob comes from the same checkout, so without one both
// are missing.
fs::path builtBobc() {
    for (const char* build : { "x64-release", "x64-debug" }) {
        const fs::path candidate = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        if (fs::exists(candidate)) {
            return candidate;
        }
    }
    return {};
}

// B-3's exit test: an error typed into a bob tab gets a squiggle from bobc's front end within a
// second or so (and loses it when undone), F12 on a send's selector goes to the message's declaration, and resting the
// pointer on a name shows bobc's hover for it.
TEST(CodetoolsBobGui, TypingAnErrorShowsBobcsSquiggleF12GoesToTheDeclarationAndHoverSaysWhatANameIs) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    const auto write = [&](const std::string& name, const std::string& text) {
        std::ofstream(folder.project() / name, std::ios::binary) << text;
    };
    write("bob.json5", "{\n  bobc: \"" + bobc.generic_string() + "\",\n  targets: [{ name: \"shop\", main: \"shop.bob\" }],\n}\n");
    write("shop.bob", "program shop, 1.0.0\n"
                      "{\n"
                      "    class Item {\n"
                      "        public { price: int64 := 0; }\n"
                      "        msg cost -> int64 { return price * 2; }\n"
                      "    }\n"
                      "    msg main: (args: array) -> int32 { item: Item; total := item cost; return total asInt32; }\n"
                      "}\n");
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "shop.bob"); return true; }));
    app.doubleClickRow("explorerTree", "shop.bob");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return editorText(app).find(L"program shop") != std::wstring::npos; }));
    const std::wstring text = editorText(app);
    const std::size_t priceAt = text.find(L"price * 2");
    ASSERT_NE(priceAt, std::wstring::npos);
    // The colors pass first, so the click lands on laid-out text.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return styleAt(app.textStyles("cppEditorText"), text.find(L"class")) == "keyword"; }));
    EXPECT_NE(styleAt(app.textStyles("cppEditorText"), priceAt), "problem");

    // "price" -> "pricey": undeclared.
    app.clickAt(app.textPoint("cppEditorText", priceAt + 5));
    const auto typed = std::chrono::steady_clock::now();
    app.type(L"y");
    const auto around = [&]() {
        std::string out = "status: " + app.property("statusMessage", "text") + "\noutput: " + app.textOf("outputText") + "\nranges near:";
        for (const guitest::Reply& range : app.textStyles("cppEditorText").objects("ranges")) {
            const auto start = static_cast<std::size_t>(range.number("start"));
            if (start + 40 > priceAt && start < priceAt + 40) {
                out += " " + std::to_string(start) + "+" + std::to_string(static_cast<int>(range.number("length"))) + ":" + range.text("style");
            }
        }
        return out;
    };
    ASSERT_TRUE(waitFor(std::chrono::seconds(6), [&]() { return styleAt(app.textStyles("cppEditorText"), priceAt + 2) == "problemQuiet"; }))
        << "no squiggle on pricey\n" << around();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - typed);
    std::cout << "squiggle after " << took.count() << " ms" << std::endl;
    EXPECT_GT(took.count(), 1500) << "the line being typed waits for a pause";
    EXPECT_LT(took.count(), 4000);
    app.key(VK_DOWN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(1), [&]() { return styleAt(app.textStyles("cppEditorText"), priceAt + 2) == "problem"; }))
        << "off the line: with its message\n" << around();
    app.key(VK_UP);

    app.key(VK_BACK);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return styleAt(app.textStyles("cppEditorText"), priceAt + 2).rfind("problem", 0) != 0; }))
        << "the squiggle stays after the fix";

    // F12 on `cost` in `item cost`: the caret goes to `msg cost` (line 5).
    const std::size_t sendAt = text.find(L"item cost") + 6;
    app.clickAt(app.textPoint("cppEditorText", sendAt));
    app.key(VK_F12);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return caretLine(app) == 5; })) << "caret line " << caretLine(app);

    // Resting the pointer on `total` in `return total`: bobc's hover in the tooltip.
    const std::size_t totalAt = editorText(app).find(L"return total") + 8;
    app.hoverText("cppEditorText", totalAt);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText() == "local total: int64"; }))
        << "tooltip: '" << app.tooltipText() << "'";
    // On `cost` in `item cost`: the message, with how the send dispatches.
    app.hoverText("cppEditorText", sendAt + 1);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.tooltipText().rfind("msg Item>>cost", 0) == 0; }))
        << "tooltip: '" << app.tooltipText() << "'";

    app.key('S', true);   // saved, so closing does not ask
    ASSERT_TRUE(app.closeWindow());
}

// Opens `name` from the Files view and waits for its text.
void openBobFile(guitest::App& app, const std::string& name, const std::wstring& expect) {
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", name); return true; }));
    app.doubleClickRow("explorerTree", name);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return editorText(app).find(expect) != std::wstring::npos; }));
}

// B-3: once bob has answered for the text, the breadcrumb and its menu show bobc's outline, which has what the
// lexer's can't (an enum's members); after an edit the lexer's stands in until bob answers again.
TEST(CodetoolsBobGui, TheBreadcrumbShowsBobcsOutline) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    std::ofstream(folder.project() / "bob.json5", std::ios::binary)
        << "{\n  bobc: \"" + bobc.generic_string() + "\",\n  targets: [{ name: \"kinds\", main: \"kinds.bob\" }],\n}\n";
    std::ofstream(folder.project() / "kinds.bob", std::ios::binary)
        << "program kinds, 1.0.0\n{\n    enum Color { red; green; }\n    msg main: (args: array) -> int32 { return 0; }\n"
           "    generic [T: type] { class Crate { public { item: T?; } } }\n}\n";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openBobFile(app, "kinds.bob", L"enum Color");
    ASSERT_FALSE(HasFatalFailure());
    const std::wstring text = editorText(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return styleAt(app.textStyles("cppEditorText"), text.find(L"enum")) == "keyword"; }));

    app.clickAt(app.textPoint("cppEditorText", text.find(L"green") + 2));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.property("cppEditorBreadcrumb", "text").find("kinds > Color > green") != std::string::npos;
    })) << app.property("cppEditorBreadcrumb", "text");

    // bob has answered for this text, so this is its outline too, not the lexer's.
    app.clickAt(app.textPoint("cppEditorText", text.find(L"Crate") + 2));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.property("cppEditorBreadcrumb", "text").find("kinds > [T: type] > Crate") != std::string::npos;
    })) << app.property("cppEditorBreadcrumb", "text");

    std::vector<std::string> entries;
    for (const guitest::MenuEntry& entry : app.openPopupBy("cppEditorBreadcrumb")) {
        entries.push_back(entry.text);
    }
    EXPECT_NE(std::find(entries.begin(), entries.end(), "        member red"), entries.end()) << entries.size();
    app.choosePopupItem("        member red");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return caretLine(app) == 3; })) << caretLine(app);

    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

namespace {

// A program importing a module beside it, with bob.json5 naming the bobc.
const char* const kTilesModule = "module tiles, 1.0.0\n"
                                 "{\n"
                                 "    interface {\n"
                                 "        class Tile {\n"
                                 "            public { size: int32 := 1; }\n"
                                 "            msg area -> int32 { return size * size; }\n"
                                 "        }\n"
                                 "    }\n"
                                 "}\n";
const char* const kTilesApp = "program app, 1.0.0\n"
                              "import tiles, 1.0;\n"
                              "{\n"
                              "    msg main: (args: array) -> int32 { t: Tile; return t area; }\n"
                              "}\n";

void writeTilesProject(TempFolder& folder, const fs::path& bobc) {
    std::ofstream(folder.project() / "bob.json5", std::ios::binary)
        << "{\n  bobc: \"" + bobc.generic_string() + "\",\n  targets: [{ name: \"app\", main: \"app.bob\" }],\n}\n";
    std::ofstream(folder.project() / "tiles.bob", std::ios::binary) << kTilesModule;
    std::ofstream(folder.project() / "app.bob", std::ios::binary) << kTilesApp;
}

}

// B-3: F12 on a message of an imported module goes to the module's source (the .bobi bobc wrote says where it came
// from), at the declaration, not to the .bobi.
TEST(CodetoolsBobGui, F12IntoAnImportedModuleOpensItsSource) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    writeTilesProject(folder, bobc);
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("buildPreset").find("debug") != std::string::npos; }));
    app.key('B', true, true);   // the module's .bobi
    ASSERT_TRUE(waitFor(std::chrono::minutes(2), [&]() { return app.property("buildStatus", "text").find("succeeded") != std::string::npos; }))
        << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    std::ifstream bobi(folder.project() / "out" / "debug" / "tiles.bobi", std::ios::binary);
    const std::string interfaceText((std::istreambuf_iterator<char>(bobi)), std::istreambuf_iterator<char>());
    EXPECT_NE(interfaceText.find("source: "), std::string::npos) << interfaceText;

    openBobFile(app, "app.bob", L"program app");
    ASSERT_FALSE(HasFatalFailure());
    const std::wstring text = editorText(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return styleAt(app.textStyles("cppEditorText"), text.find(L"import")) == "keyword"; }));
    app.clickAt(app.textPoint("cppEditorText", text.find(L"t area") + 3));
    app.key(VK_F12);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return editorText(app).find(L"module tiles") == 0; }))
        << "the active tab: " << app.textOf("cppEditorText").substr(0, 80);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return caretLine(app) == 6; })) << "caret line " << caretLine(app);
    ASSERT_TRUE(app.closeWindow());
}

// B-3: with the module open and edited (not saved, not built), the program importing it is checked against the module's
// text: renaming `area` puts a squiggle on the send in app.bob, and renaming it back takes it away.
TEST(CodetoolsBobGui, AnImportersSquiggleFollowsAnOpenModulesUnsavedText) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    writeTilesProject(folder, bobc);
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    // No build, so no tiles.bobi anywhere, and tiles.bob isn't in a tab: the folder's file is the interface.
    openBobFile(app, "app.bob", L"program app");
    ASSERT_FALSE(HasFatalFailure());
    const std::wstring appText = editorText(app);
    const std::size_t sendAt = appText.find(L"t area") + 2;
    app.click("cppEditorText");
    EXPECT_FALSE(waitFor(std::chrono::seconds(3), [&]() { return styleAt(app.textStyles("cppEditorText"), appText.find(L"tiles")).rfind("problem", 0) == 0; }))
        << "the module beside it wasn't found";

    // tiles.bob: `area` -> `areas`, unsaved.
    openBobFile(app, "tiles.bob", L"module tiles");
    ASSERT_FALSE(HasFatalFailure());
    const std::wstring tilesText = editorText(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return styleAt(app.textStyles("cppEditorText"), tilesText.find(L"class")) == "keyword"; }));
    app.clickAt(app.textPoint("cppEditorText", tilesText.find(L"area ->") + 4));
    app.type(L"s");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"msg areas ->") != std::wstring::npos; }));

    openBobFile(app, "app.bob", L"program app");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return styleAt(app.textStyles("cppEditorText"), sendAt) == "problem"; }))
        << "no squiggle on `area` in app.bob";

    openBobFile(app, "tiles.bob", L"module tiles");
    ASSERT_FALSE(HasFatalFailure());
    app.clickAt(app.textPoint("cppEditorText", editorText(app).find(L"areas ->") + 5));   // the explorer had the keys
    app.key(VK_BACK);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"msg area ->") != std::wstring::npos; }));
    app.key('S', true);
    openBobFile(app, "app.bob", L"program app");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return styleAt(app.textStyles("cppEditorText"), sendAt) != "problem"; }))
        << "the squiggle stays after the rename back";
    ASSERT_TRUE(app.closeWindow());
}

// B-3: bob's diagnostics while typing are rows in Problems (beside the build's); a fix with a range is applied from Problems
// ("Apply fix") and from the quick-fix menu (Ctrl+.), each one undo step.
TEST(CodetoolsBobGui, AFixItIsAppliedFromProblemsAndFromTheQuickFixMenu) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    std::ofstream(folder.project() / "bob.json5", std::ios::binary)
        << "{\n  bobc: \"" + bobc.generic_string() + "\",\n  targets: [{ name: \"setter\", main: \"setter.bob\" }],\n}\n";
    std::ofstream(folder.project() / "setter.bob", std::ios::binary)
        << "program setter, 1.0.0\n{\n    class Counter { private { raw: int64; } msg count := (n: int64) { raw := n; } }\n"
           "    msg main: (args: array) -> int32 {\n        c: Counter;\n        c count: 5;\n        return 0;\n    }\n}\n";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    app.chooseMenuItem("menuBar", "View", "Problems");
    openBobFile(app, "setter.bob", L"program setter");
    ASSERT_FALSE(HasFatalFailure());

    // The row, with its fix, and nothing built.
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").number("rowCount") == 1; }))
        << app.table("problemsTable").raw();
    const std::string row = app.table("problemsTable").objects("rows").front().text("text");
    EXPECT_NE(row.find("sema.setterSyntax"), std::string::npos) << row;
    EXPECT_NE(row.find("fix: replace 'count:' with 'count :='"), std::string::npos) << row;

    app.clickTableRow("problemsTable", "sema.setterSyntax");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("problemsApplyFixButton").enabled; }));
    app.click("problemsApplyFixButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"c count := 5;") != std::wstring::npos; }))
        << app.textOf("cppEditorText") << "\nstatus: " << app.property("statusMessage", "text");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").number("rowCount") == 0; }))
        << "the server checked the fixed text: " << app.table("problemsTable").raw();

    // One undo step takes it back, and the problem with it.
    app.click("cppEditorText");
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"c count: 5;") != std::wstring::npos; }))
        << app.textOf("cppEditorText");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").number("rowCount") == 1; }));

    // Ctrl+. on the line: the quick-fix menu.
    const std::wstring text = editorText(app);
    app.clickAt(app.textPoint("cppEditorText", text.find(L"c count:") + 3));
    const std::vector<guitest::MenuEntry> entries = app.openPopupByKey(VK_OEM_PERIOD, true);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].text, "Replace 'count:' with 'count :='");
    app.choosePopupItem("Replace 'count:' with 'count :='");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"c count := 5;") != std::wstring::npos; }))
        << app.textOf("cppEditorText");
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"c count: 5;") != std::wstring::npos; }))
        << "one undo step: " << app.textOf("cppEditorText");
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

// B-3: Edit > Complete (Ctrl+Space) after a receiver and a space lists the selectors of its static type from bob,
// filtered by what is typed; choosing one replaces the word as one undo step.
namespace {

// The names the completion list shows (empty when it is closed), and the selected one.
std::vector<std::string> completionNames(guitest::App& app) {
    std::vector<std::string> out;
    try {
        for (const guitest::DrawnItem& item : app.items("completionList")) {
            out.push_back(item.text);
        }
    }
    catch (const std::exception&) {
        // closed: the popup isn't showing
    }
    return out;
}

std::string completionSelected(guitest::App& app) {
    try {
        for (const guitest::DrawnItem& item : app.items("completionList")) {
            if (item.selected) {
                return item.text;
            }
        }
    }
    catch (const std::exception&) {
    }
    return std::string();
}

std::string join(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
        out += (out.empty() ? "" : ", ") + name;
    }
    return out;
}

}

TEST(CodetoolsBobGui, CompleteListsTheReceiversSelectors) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    std::ofstream(folder.project() / "bob.json5", std::ios::binary)
        << "{\n  bobc: \"" + bobc.generic_string() + "\",\n  targets: [{ name: \"shop\", main: \"shop.bob\" }],\n}\n";
    std::ofstream(folder.project() / "shop.bob", std::ios::binary)
        << "program shop, 1.0.0\n{\n    class Item {\n        public { price: int64 := 0; }\n"
           "        msg cost -> int64 { return price * 2; }\n        msg costWithTax: (rate: int64) -> int64 { return price + rate; }\n    }\n"
           "    msg main: (args: array) -> int32 { item: Item; total := item cost; return total asInt32; }\n}\n";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openBobFile(app, "shop.bob", L"program shop");
    ASSERT_FALSE(HasFatalFailure());
    const std::wstring text = editorText(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return styleAt(app.textStyles("cppEditorText"), text.find(L"class")) == "keyword"; }));

    // "item cost" -> "item co|", then Ctrl+Space: the list under the caret.
    const std::size_t costAt = text.find(L"item cost") + 5;
    app.clickAt(app.textPoint("cppEditorText", costAt + 4));
    app.key(VK_BACK);
    app.key(VK_BACK);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"item co;") != std::wstring::npos; }));
    app.key(VK_SPACE, true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return completionNames(app) == std::vector<std::string>{ "copy", "cost", "costWithTax:" }; }))
        << join(completionNames(app));
    EXPECT_EQ(completionSelected(app), "copy");
    app.key(VK_DOWN);
    app.key(VK_DOWN);
    EXPECT_EQ(completionSelected(app), "costWithTax:");
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"item costWithTax:;") != std::wstring::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_TRUE(completionNames(app).empty());
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"item co;") != std::wstring::npos; }))
        << "one undo step: " << app.textOf("cppEditorText");

    // A space after the receiver lists its selectors on its own; typing narrows them; Escape closes the list.
    app.key(VK_BACK);
    app.key(VK_BACK);
    app.key(VK_BACK);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return editorText(app).find(L"item;") != std::wstring::npos; }));
    app.type(L" ");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        const std::vector<std::string> names = completionNames(app);
        return std::find(names.begin(), names.end(), "cost") != names.end();
    })) << join(completionNames(app));
    app.type(L"cos");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return completionNames(app) == std::vector<std::string>{ "cost", "costWithTax:" }; }))
        << join(completionNames(app));
    app.key(VK_ESCAPE);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return completionNames(app).empty(); }));
    EXPECT_NE(editorText(app).find(L"item cos;"), std::wstring::npos);
    // A space after a word that isn't a receiver (a keyword here) shows nothing.
    app.clickAt(app.textPoint("cppEditorText", editorText(app).find(L"return total") + 6));
    app.type(L" ");
    ::Sleep(1500);
    EXPECT_TRUE(completionNames(app).empty()) << join(completionNames(app));

    // Typing a plain word lists the names in scope: "tot" after "return " lists the local `total`.
    app.type(L"tot");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return completionNames(app) == std::vector<std::string>{ "total" }; }))
        << join(completionNames(app));
    app.key(VK_ESCAPE);
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

// ---- crash containment (docs/ide-bob-plan.md, "Crash containment as built"); the faults need a Debug codetools ----

namespace {

std::string faultyProgram(const std::string& name, const std::string& kind) {
    return "program " + name + ", 1.0.0\n# bob-test-fault: " + kind + "\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
}

const char* const kUndeclared = "program good, 1.0.0\n{\n    msg main: (args: array) -> int32 { return nope; }\n}\n";

void writeProject(TempFolder& folder, const fs::path& bobc, const std::vector<std::pair<std::string, std::string>>& files) {
    std::ofstream(folder.project() / "bob.json5", std::ios::binary)
        << "{\n  bobc: \"" + bobc.generic_string() + "\",\n  targets: [{ name: \"good\", main: \"good.bob\" }],\n}\n";
    for (const auto& file : files) {
        std::ofstream(folder.project() / file.first, std::ios::binary) << file.second;
    }
}

bool showsNoticeWith(guitest::App& app, const std::string& part) {
    return waitFor(std::chrono::seconds(30), [&]() { return app.property("editorNoticeText", "text").find(part) != std::string::npos; });
}

// Only once a crash or a loop is over: bob answers for good.bob.
bool showsTheUndeclaredName(guitest::App& app) {
    const std::size_t at = editorText(app).find(L"nope");
    return at != std::wstring::npos &&
           waitFor(std::chrono::seconds(30), [&]() { return styleAt(app.textStyles("cppEditorText"), at + 1).rfind("problem", 0) == 0; });
}

bool outputHas(guitest::App& app, const std::string& part) {
    return waitFor(std::chrono::seconds(30), [&]() { return app.textOf("outputText").find(part) != std::string::npos; });
}

std::size_t dumpsUnder(const fs::path& folder) {
    std::size_t count = 0;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(folder)) {
        count += entry.path().extension() == ".dmp" ? 1 : 0;
    }
    return count;
}

}  // namespace

TEST(CodetoolsBobGui, ACrashInBobStopsOneFileUntilItsTextChanges) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    writeProject(folder, bobc, { { "good.bob", kUndeclared }, { "bad.bob", faultyProgram("bad", "stack") } });
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp", "--test-bob-faults" });
    openBobFile(app, "bad.bob", L"program bad");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(showsNoticeWith(app, "bob analysis stopped for this file after a crash")) << app.textOf("outputText");
    EXPECT_TRUE(outputHas(app, "stack overflow"));
    EXPECT_TRUE(outputHas(app, ".dmp"));
    EXPECT_EQ(dumpsUnder(folder.session().parent_path()), 1u);

    // Its text changes (the fault's line becomes another comment): analyzed again.
    const std::size_t at = editorText(app).find(L"fault:");
    app.clickAt(app.textPoint("cppEditorText", at + 2));
    app.type(L"x");
    EXPECT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !app.find("editorNotice").visible; }));
    app.key('S', true);

    openBobFile(app, "good.bob", L"program good");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(showsTheUndeclaredName(app)) << app.textOf("outputText");
    EXPECT_EQ(app.textOf("outputText").find("separate process"), std::string::npos);
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsBobGui, ASecondCrashMovesBobToASeparateProcess) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    writeProject(folder, bobc, { { "good.bob", kUndeclared }, { "bad.bob", faultyProgram("bad", "null") } });
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp", "--test-bob-faults" });
    openBobFile(app, "bad.bob", L"program bad");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(showsNoticeWith(app, "after a crash")) << app.textOf("outputText");
    app.click("editorNoticeAction");   // Try again: the same text, the same crash
    ASSERT_TRUE(outputHas(app, "bob analysis runs in a separate process until codetools closes")) << app.textOf("outputText");
    EXPECT_TRUE(outputHas(app, "--serve started"));
    EXPECT_TRUE(showsNoticeWith(app, "after a crash"));
    app.click("editorNoticeAction");   // bobc has no test faults
    EXPECT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !app.find("editorNotice").visible; }));
    openBobFile(app, "good.bob", L"program good");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(showsTheUndeclaredName(app)) << app.textOf("outputText");
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsBobGui, ALargeFileIsAnalyzedOnlyWhenTurnedOn) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    std::string large = kUndeclared;
    for (std::size_t i = 0; i < 1100; ++i) {
        large += std::string(1000, ' ') + "\n";
    }
    TempFolder folder;
    writeProject(folder, bobc, { { "good.bob", large } });
    const fs::path settings = folder.session().parent_path() / "settings.json5";
    std::ofstream(settings) << "{ editor: { largeFileAnalysisMB: 1 } }";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--settings", settings.string(), "--no-mcp" });
    openBobFile(app, "good.bob", L"program good");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(showsNoticeWith(app, "Large file"));
    std::this_thread::sleep_for(std::chrono::seconds(3));   // longer than an analysis takes
    const std::size_t at = editorText(app).find(L"nope");
    EXPECT_NE(styleAt(app.textStyles("cppEditorText"), at + 1).rfind("problem", 0), 0u);
    app.click("editorNoticeAction");   // Turn on
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("editorNotice").visible; }));
    EXPECT_TRUE(showsTheUndeclaredName(app)) << app.textOf("outputText");
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsBobGui, AnInternalErrorInBobStopsOnlyItsFile) {
    const fs::path bobc = builtBobc();
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    TempFolder folder;
    writeProject(folder, bobc, { { "good.bob", kUndeclared }, { "bad.bob", faultyProgram("bad", "internal") } });
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp", "--test-bob-faults" });
    openBobFile(app, "bad.bob", L"program bad");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(showsNoticeWith(app, "after an internal error in bob")) << app.textOf("outputText");
    openBobFile(app, "good.bob", L"program good");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(showsTheUndeclaredName(app)) << app.textOf("outputText");
    EXPECT_EQ(dumpsUnder(folder.session().parent_path()), 0u);
    ASSERT_TRUE(app.closeWindow());
}
