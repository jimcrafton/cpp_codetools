// GUI test of bob editing (docs/ide-bob-plan.md, B-1): one of bob's own test programs opens highlighted, folded and
// outlined (the breadcrumb and its outline menu), and Ctrl+/, Enter and a typed } work on it.

#include "GuiDriver.h"

#include <gtest/gtest.h>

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
    EXPECT_EQ(styleAt(styles, text.find(L"setters,")), "type");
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
    EXPECT_TRUE(hasFoldAt(styles, classAt + std::wstring(L"class Framed {").size()));
    EXPECT_TRUE(hasFoldAt(styles, text.find_first_of(L"\r\n")));   // the end of the first comment line
    EXPECT_FALSE(hasFoldAt(styles, text.find(L"public { frame") + std::wstring(L"public {").size())) << "a block on one line";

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
    EXPECT_EQ(0, static_cast<int>(app.table("problemsTable").number("rowCount")));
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

// B-3's exit test: with a bobc that has --serve, an error typed into a bob tab gets a squiggle from bobc's front end within a
// second or so (and loses it when undone), F12 on a send's selector goes to the message's declaration, and resting the
// pointer on a name shows bobc's hover for it.
TEST(CodetoolsBobGui, TypingAnErrorShowsBobcsSquiggleF12GoesToTheDeclarationAndHoverSaysWhatANameIs) {
    fs::path bobc;
    for (const char* build : { "x64-release", "x64-debug" }) {
        const fs::path candidate = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        if (bobc.empty() && fs::exists(candidate)) {
            const std::wstring command = L"\"" + candidate.wstring() + L"\" --help";
            FILE* pipe = ::_wpopen(command.c_str(), L"r");
            std::string help;
            for (char buffer[512]; pipe != nullptr && std::fgets(buffer, sizeof buffer, pipe) != nullptr;) {
                help += buffer;
            }
            if (pipe != nullptr) {
                ::_pclose(pipe);
            }
            if (help.find("--serve") != std::string::npos) {
                bobc = candidate;
            }
        }
    }
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc with --serve under " << BOB_TEST_ROOT;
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
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return styleAt(app.textStyles("cppEditorText"), priceAt + 2) == "problem"; }))
        << "no squiggle on pricey\n" << around();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - typed);
    std::cout << "squiggle after " << took.count() << " ms" << std::endl;
    EXPECT_LT(took.count(), 2000) << "B-3 asks for about a second";

    app.key(VK_BACK);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return styleAt(app.textStyles("cppEditorText"), priceAt + 2) != "problem"; }))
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
