// Format Document / Selection (clang-format), format on save, and libclang's quick fixes (docs/feature-roadmap.md rows 27 and 28).
// FormatMcp needs no mouse or keyboard. Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=Format*:ClangFix*

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* kMessy = "int  one( ){\nreturn 1;}\nint  two( ){\nreturn 2;}\n";
const char* kTidy = "int one() { return 1; }\nint two() { return 2; }\n";

class Folder {
public:
    explicit Folder(const std::string& editorSettings = {}) {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_format_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("compile_flags.txt", "-xc++\n-std=c++17\n");
        std::ofstream(root_ / "settings.json5", std::ios::binary)
            << "{ mcp: { policy: \"standard\" }, editor: { " << editorSettings << " } }";
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path file(const std::string& name) const { return project() / name; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(file(name), std::ios::binary) << text; }
    std::string read(const std::string& name) const {
        std::ifstream in(file(name), std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }
    std::vector<std::string> arguments(const std::string& pipe = {}) const {
        std::vector<std::string> out{ project().string(), "--session", (root_ / "session.json5").string(), "--settings",
                                      (root_ / "settings.json5").string() };
        out.push_back(pipe.empty() ? "--no-mcp" : "--mcp-pipe");
        if (!pipe.empty()) {
            out.push_back(pipe);
        }
        return out;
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

// The property comes as JSON: without its quotes.
std::string status(guitest::App& app) {
    const std::string value = app.property("statusMessage", "text");
    return value.size() >= 2 && value.front() == '"' ? value.substr(1, value.size() - 2) : value;
}

bool textIs(guitest::App& app, const std::string& text) {
    return waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == text; });
}

void open(guitest::App& app, const std::string& name, const std::string& start) {
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.findRow("explorerTree", name).text.empty(); }));
    app.doubleClickRow("explorerTree", name);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText").rfind(start, 0) == 0; })) << name;
    app.clickAt(app.textPoint("cppEditorText", 1));   // the keys go there
}

bool problems(guitest::App& app, int count) {
    return waitFor(std::chrono::seconds(20), [&]() { return app.table("problemsTable").number("rowCount") == count; });
}

std::string pipeName() {
    return "\\\\.\\pipe\\codetools-format-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(::GetTickCount64());
}

std::string text(const mcp::JsonReply& reply) { return mcp::toJsonText(reply); }

std::string json(const std::string& value) {
    std::string out = "\"";
    for (const char c : value) {
        out += c == '\\' || c == '"' ? std::string("\\") + c : std::string(1, c);
    }
    return out + "\"";
}

bool has(const std::string& all, const std::string& part) { return all.find(part) != std::string::npos; }

double msSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

}  // namespace

TEST(FormatGui, ShiftAltFFormatsTheFileAsOneUndoStep) {
    Folder folder;
    folder.write(".clang-format", "BasedOnStyle: LLVM\n");
    folder.write("a.cpp", kMessy);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "int  one");
    app.clickAt(app.textPoint("cppEditorText", std::string(kMessy).find("two") + 1));
    app.key('F', false, true, true);
    ASSERT_TRUE(textIs(app, kTidy)) << app.textOf("cppEditorText") << status(app);
    EXPECT_TRUE(has(status(app), "Formatted: ")) << status(app);
    EXPECT_EQ(app.caret("cppEditorText").number("line"), 2) << "the caret stays on two";
    app.key('Z', true);
    ASSERT_TRUE(textIs(app, kMessy)) << app.textOf("cppEditorText");
    app.key('S', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return has(status(app), "Saved"); }));
    EXPECT_EQ(folder.read("a.cpp"), kMessy) << "formatting on save is off unless chosen";
    ASSERT_TRUE(app.closeWindow());
}

TEST(FormatGui, FormatSelectionTouchesOnlyThoseLines) {
    Folder folder;
    folder.write(".clang-format", "BasedOnStyle: LLVM\n");
    folder.write("a.cpp", kMessy);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "int  one");
    const std::size_t two = std::string(kMessy).find("int  two");
    app.clickAt(app.textPoint("cppEditorText", two + 1));
    app.key(VK_HOME);
    app.key(VK_DOWN, false, true);
    app.key(VK_END, false, true);
    app.key('K', true);
    app.key('F', true);
    EXPECT_TRUE(textIs(app, "int  one( ){\nreturn 1;}\nint two() { return 2; }\n")) << app.textOf("cppEditorText") << status(app);
    app.key('Z', true);
    ASSERT_TRUE(textIs(app, kMessy));
    app.key('S', true);   // undone is still modified: closing would ask
    ASSERT_TRUE(app.closeWindow());
}

TEST(FormatGui, WithoutAStyleItSaysSoAndABrokenOneItsLine) {
    Folder folder;
    folder.write("a.cpp", kMessy);
    folder.write("CMakeLists.txt", "project( x )\n");
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "int  one");
    app.key('F', false, true, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return status(app) == "No .clang-format for this file"; })) << status(app);
    folder.write(".clang-format", "BasedOnStyle: LLVM\nIndentWidht: 3\n");
    app.key('F', false, true, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return has(status(app), ".clang-format:2: ") && has(status(app), "IndentWidht"); })) << status(app);
    EXPECT_EQ(app.textOf("cppEditorText"), kMessy);

    open(app, "CMakeLists.txt", "project");
    bool found = false;
    for (const guitest::MenuEntry& entry : app.openMenu("menuBar", "Edit")) {
        if (entry.text.rfind("Format Document", 0) == 0) {
            found = true;
            EXPECT_FALSE(entry.enabled);
            EXPECT_EQ(entry.text, "Format Document (CMake files aren't formatted)");
        }
    }
    EXPECT_TRUE(found);
    app.closeMenu();
    ASSERT_TRUE(app.closeWindow());
}

TEST(FormatGui, SavingFormatsAsAnUndoStepOfItsOwn) {
    Folder folder("formatOnSave: true, formatFallbackStyle: \"LLVM\"");
    folder.write("a.cpp", kMessy);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "a.cpp", "int  one");
    app.key(VK_END, true);
    app.type(L"int  x;");
    app.key('S', true);
    ASSERT_TRUE(textIs(app, std::string(kTidy) + "int x;")) << app.textOf("cppEditorText") << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return folder.read("a.cpp") == std::string(kTidy) + "int x;"; })) << folder.read("a.cpp");
    app.key('Z', true);
    EXPECT_TRUE(textIs(app, std::string(kMessy) + "int  x;")) << "what was typed stays: " << app.textOf("cppEditorText");
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

TEST(ClangFixGui, CtrlPeriodOffersAndAppliesAFixAndLeavesOutAStaleOne) {
    Folder folder;
    const std::string source = "struct Box { int length; int f(); int g(); };\nint Box::f() { return lenght; }\nint Box::g() { return lenght; }\n";
    folder.write("a.cpp", source);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    app.chooseMenuItem("menuBar", "View", "Problems");
    open(app, "a.cpp", "struct Box");
    ASSERT_TRUE(problems(app, 2)) << app.table("problemsTable").raw() << status(app);
    EXPECT_TRUE(has(app.table("problemsTable").raw(), "fix: replace 'lenght' with 'length'")) << app.table("problemsTable").raw();

    app.clickAt(app.textPoint("cppEditorText", source.find("lenght") + 2));
    std::vector<guitest::MenuEntry> entries = app.openPopupByKey(VK_OEM_PERIOD, true);
    ASSERT_GE(entries.size(), 2u);
    EXPECT_EQ(entries.front().text, "Replace 'lenght' with 'length'");
    EXPECT_EQ(entries.back().text, "Fix all 2 like this in the file");
    app.choosePopupItem("Replace 'lenght' with 'length'");
    std::string fixed = source;
    fixed.replace(fixed.find("lenght"), 6, "length");
    ASSERT_TRUE(textIs(app, fixed)) << app.textOf("cppEditorText") << status(app);
    app.key('Z', true);
    ASSERT_TRUE(textIs(app, source)) << "one undo step";
    ASSERT_TRUE(problems(app, 2));

    app.openPopupByKey(VK_OEM_PERIOD, true);
    app.choosePopupItem("Fix all 2 like this in the file");
    fixed.replace(fixed.find("lenght"), 6, "length");
    ASSERT_TRUE(textIs(app, fixed)) << app.textOf("cppEditorText") << status(app);
    app.key('Z', true);
    ASSERT_TRUE(textIs(app, source)) << "one undo step for both";
    ASSERT_TRUE(problems(app, 2));

    // The text moved on, and Ctrl+. at once, before the next parse can have found it again: nothing for the old text.
    app.clickAt(app.textPoint("cppEditorText", source.find("lenght") + 2));
    app.pressKey('X');
    app.pressKey(VK_OEM_PERIOD, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(3), [&]() { return status(app) == "No quick fixes on line 2"; })) << status(app);
    app.key('Z', true);
    ASSERT_TRUE(textIs(app, source));
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

TEST(ClangFixGui, TheLightBulbInTheMarginOpensTheMenu) {
    Folder folder;
    const std::string source = "int f() {\n    int x = 1\n    return x;\n}\n";
    folder.write("a.cpp", source);
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    app.chooseMenuItem("menuBar", "View", "Problems");
    open(app, "a.cpp", "int f()");
    ASSERT_TRUE(problems(app, 1)) << app.table("problemsTable").raw();
    app.clickAt(app.textPoint("cppEditorText", source.find("int x") + 1));
    const guitest::ScreenRect editor = app.find("cppEditorText");
    const POINT line = app.textPoint("cppEditorText", source.find("int x"));
    app.clickAt(POINT{ static_cast<LONG>(editor.x + 8), line.y }, true, false);   // the menu's modal loop: no wait for idle
    app.choosePopupItem("Insert ';'");
    std::string fixed = source;
    fixed.insert(fixed.find("= 1") + 3, ";");
    EXPECT_TRUE(textIs(app, fixed)) << app.textOf("cppEditorText") << status(app);
    app.key('S', true);
    ASSERT_TRUE(app.closeWindow());
}

TEST(FormatMcp, FormatsADocumentAndListsClangsFixes) {
    Folder folder;
    folder.write(".clang-format", "BasedOnStyle: LLVM\n");
    folder.write("a.cpp", kMessy);
    folder.write("b.cpp", "struct Box { int length; int f(); };\nint Box::f() { return lenght; }\n");
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
    guitest::McpClient client(pipe);
    const std::string path = "{\"path\":" + json(folder.file("a.cpp").string());
    std::string answer = text(client.call("format_document", path + ",\"lines\":\"3-4\"}"));
    EXPECT_TRUE(has(answer, "\"ok\":true")) << answer;
    EXPECT_TRUE(has(answer, "\"startLine\":3")) << answer;
    EXPECT_EQ(app.textOf("cppEditorText"), "int  one( ){\nreturn 1;}\nint two() { return 2; }\n");
    answer = text(client.call("format_document", path + "}"));
    EXPECT_TRUE(has(answer, "\"ok\":true")) << answer;
    EXPECT_EQ(app.textOf("cppEditorText"), kTidy);
    EXPECT_EQ(folder.read("a.cpp"), kMessy) << "not saved";
    answer = text(client.call("format_document", path + "}"));
    EXPECT_TRUE(has(answer, "\"changes\":0")) << answer;
    EXPECT_TRUE(has(text(client.call("format_document", path + ",\"lines\":\"x\"}")), "\"ok\":false"));
    answer = text(client.call("format_document", "{\"path\":" + json(folder.file("compile_flags.txt").string()) + "}"));
    EXPECT_TRUE(has(answer, "\"ok\":false")) << answer;

    client.call("open_document", "{\"path\":" + json(folder.file("b.cpp").string()) + "}");
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        answer = text(client.call("list_problems", "{}"));
        return has(answer, "lenght");
    })) << answer;
    EXPECT_TRUE(has(answer, "\"replace\":\"lenght\",\"with\":\"length\",\"line\":2,\"column\":23,\"endLine\":2,\"endColumn\":29")) << answer;
    answer = text(client.call("edit_document", "{\"path\":" + json(folder.file("b.cpp").string()) +
                                                   ",\"line\":2,\"column\":23,\"endLine\":2,\"endColumn\":29,\"newText\":\"length\"}"));
    EXPECT_TRUE(has(answer, "\"ok\":true")) << answer;
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !has(text(client.call("list_problems", "{}")), "lenght"); }));
}

// docs/benchmarks.md, "Format Document": CODETOOLS_FORMAT_SOURCE is a C++ file, repeated up to each size and formatted as LLVM.
TEST(FormatMcp, DISABLED_TimesFormattingBigFiles) {
    char source[MAX_PATH] = {};
    if (::GetEnvironmentVariableA("CODETOOLS_FORMAT_SOURCE", source, MAX_PATH) == 0) {
        GTEST_SKIP() << "CODETOOLS_FORMAT_SOURCE isn't set";
    }
    std::ifstream in(source, std::ios::binary);
    std::ostringstream one;
    one << in.rdbuf();
    ASSERT_FALSE(one.str().empty());
    Folder folder("formatFallbackStyle: \"LLVM\"");
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
    guitest::McpClient client(pipe);
    for (const std::size_t size : { std::size_t(100) << 10, std::size_t(1) << 20, std::size_t(10) << 20 }) {
        std::string all;
        while (all.size() < size) {
            all += one.str();
        }
        all.resize(all.rfind('\n', size) + 1);
        const std::string name = std::to_string(size >> 10) + ".cpp";
        folder.write(name, all);
        const std::string path = "{\"path\":" + json(folder.file(name).string()) + "}";
        client.call("open_document", path);
        ::Sleep(size > (std::size_t(1) << 20) ? 15000 : 4000);   // colors and the first parse
        const auto start = std::chrono::steady_clock::now();
        std::future<std::string> done = std::async(std::launch::async, [&]() { return text(client.call("format_document", path)); });
        double longest = 0.0;   // the UI thread answers the driver: how long it was kept from it
        while (done.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) {
            const auto asked = std::chrono::steady_clock::now();
            app.property("statusMessage", "text");
            longest = msSince(asked) > longest ? msSince(asked) : longest;
        }
        std::printf("%6zu KB: %7.0f ms, UI thread busy for at most %6.0f ms  %s\n", all.size() >> 10, msSince(start), longest, done.get().substr(0, 200).c_str());
        std::fflush(stdout);
    }
}
