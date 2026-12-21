// GUI test of bob editing (docs/ide-bob-plan.md, B-1): one of bob's own test programs opens highlighted, folded and
// outlined (the breadcrumb and its outline menu), and Ctrl+/, Enter and a typed } work on it.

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
