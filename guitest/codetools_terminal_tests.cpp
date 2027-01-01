// GUI tests of the Terminal panel (docs/feature-roadmap.md, feature 38, TM-2): a real shell, real keys.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>

namespace {

// The user's own clipboard text, put back at the end. usable: it held text or nothing, so nothing is lost.
class ClipboardKeeper {
public:
    ClipboardKeeper() : usable(::CountClipboardFormats() == 0 || ::IsClipboardFormatAvailable(CF_UNICODETEXT)), kept_(text()) {}
    ~ClipboardKeeper() {
        if (usable) {
            set(kept_);
        }
    }
    static std::wstring text() {
        std::wstring out;
        if (opened()) {
            if (HANDLE data = ::GetClipboardData(CF_UNICODETEXT)) {
                out = static_cast<const wchar_t*>(::GlobalLock(data));
                ::GlobalUnlock(data);
            }
            ::CloseClipboard();
        } else {
            ADD_FAILURE() << "another program holds the clipboard";
        }
        return out;
    }
    static void set(const std::wstring& text) {
        if (!opened()) {
            ADD_FAILURE() << "another program holds the clipboard";
            return;
        }
        ::EmptyClipboard();
        if (!text.empty()) {
            const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
            HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
            memcpy(::GlobalLock(memory), text.c_str(), bytes);
            ::GlobalUnlock(memory);
            ::SetClipboardData(CF_UNICODETEXT, memory);
        }
        ::CloseClipboard();
    }
    const bool usable;

    // Keeps the clipboard from other programs while it lives.
    class Hold {
    public:
        Hold() : held(opened()) {}
        ~Hold() {
            if (held) {
                ::CloseClipboard();
            }
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        const bool held;
    };

private:
    // Other programs look at the clipboard whenever it changes: it is theirs for a moment.
    static bool opened() {
        for (int attempt = 0; attempt < 100; ++attempt) {
            if (::OpenClipboard(nullptr)) {
                return true;
            }
            ::Sleep(20);
        }
        return false;
    }
    std::wstring kept_;
};

namespace fs = std::filesystem;

bool waitFor(const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (done()) {
            return true;
        }
        ::Sleep(50);
    }
    return false;
}

class TerminalGui : public testing::Test {
protected:
    TerminalGui()
        : root_(fs::canonical(fs::temp_directory_path()) / ("codetools_gui_term_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(root_ / "folder");
        std::ofstream(root_ / "folder" / "notes.txt") << "some notes\n";
    }
    ~TerminalGui() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    std::vector<std::string> arguments() const {
        return {(root_ / "folder").string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp"};
    }

    static std::string screen(guitest::App& app) {
        std::string text;
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            if (item.kind == "line") {
                text += item.text + "\n";
            }
        }
        return text;
    }
    static guitest::DrawnItem cursor(guitest::App& app) {
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            if (item.kind == "cursor") {
                return item;
            }
        }
        return {};
    }
    static std::string selection(guitest::App& app) {
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            if (item.kind == "selection") {
                return item.text;
            }
        }
        return {};
    }
    // "text -> file name|line,column" of the link the pointer is on.
    static std::string link(guitest::App& app) {
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            if (item.kind == "link") {
                return item.text + " -> " + item.detail.substr(item.detail.find_last_of("\\/") + 1);
            }
        }
        return {};
    }
    // The middle of a character: `column` of the line in view that is `text`.
    static POINT place(guitest::App& app, const std::string& text, double column) {
        const std::vector<guitest::DrawnItem> items = app.items("terminalView");
        const std::string size = cursor(app).detail;
        const double columns = std::stod(size.substr(size.find("size ") + 5));
        for (const guitest::DrawnItem& item : items) {
            if (item.kind == "line" && item.text == text) {
                return POINT{static_cast<LONG>(item.x + item.w / columns * column), static_cast<LONG>(item.y + item.h / 2)};
            }
        }
        throw std::runtime_error("no line \"" + text + "\"");
    }
    static bool shows(guitest::App& app, const std::string& text) {
        return waitFor([&]() { return screen(app).find(text) != std::string::npos; });
    }
    static void open(guitest::App& app) {
        app.chooseMenuItem("menuBar", "View", "Terminal");
        ASSERT_TRUE(shows(app, "folder>")) << screen(app);
    }
    static void run(guitest::App& app, const std::wstring& command) {
        app.type(command);
        app.key(VK_RETURN);
    }

    fs::path root_;
};

} // namespace

TEST_F(TerminalGui, TypesRunsAndEdits) {
    guitest::App app(CODETOOLS_EXE, arguments());
    EXPECT_EQ(screen(app).find("PS "), std::string::npos) << "no shell before the user asks for one";
    open(app);
    EXPECT_EQ(app.focusedName(), "terminalView");
    run(app, L"'joi' + 'ned'");
    EXPECT_TRUE(shows(app, "\njoined\n")) << screen(app);

    // Backspace, Left, and Ctrl+W (which must delete a word here, not close a document).
    app.type(L"'one' + 'twoo");
    app.key(VK_BACK);
    app.type(L"'");
    app.key(VK_HOME);
    app.type(L"'x' + ");
    app.key(VK_RETURN);
    EXPECT_TRUE(shows(app, "\nxonetwo\n")) << screen(app);
    app.type(L"'kept' wrong");
    app.key('W', true);
    app.key(VK_RETURN);
    EXPECT_TRUE(shows(app, "\nkept\n")) << screen(app);

    app.key(VK_UP);
    EXPECT_TRUE(waitFor([&]() { return screen(app).rfind("'kept'") > screen(app).find("\nkept\n"); })) << "the command history";
}

TEST_F(TerminalGui, CtrlCStopsACommandAndTheScrollbackScrolls) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"ping -t 127.0.0.1");
    ASSERT_TRUE(shows(app, "TTL")) << screen(app);
    app.key('C', true);
    ASSERT_TRUE(shows(app, "Control-C")) << screen(app);
    ::Sleep(300);
    run(app, L"1..200 | % { \"n$_\" }");
    ASSERT_TRUE(shows(app, "\nn200\n")) << screen(app);
    EXPECT_EQ(screen(app).find("\nn100\n"), std::string::npos);
    app.wheel("terminalView", 33);
    EXPECT_TRUE(shows(app, "\nn100\n")) << screen(app);
    app.type(L"#");
    EXPECT_TRUE(shows(app, "\nn200\n")) << "typing goes back to the end\n" << screen(app);
}

TEST_F(TerminalGui, TheShellHasThePanelsSize) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    app.resizeWindow(1300, 800);
    app.click("terminalView");
    const auto sizeText = [&]() {
        const std::string detail = cursor(app).detail;
        return detail.substr(detail.find("size ") + 5);
    };
    const auto agree = [&]() {
        run(app, L"'is ' + [Console]::WindowWidth + 'x' + [Console]::WindowHeight");
        return shows(app, "is " + sizeText() + "\n");
    };
    ::Sleep(500);
    const std::string before = sizeText();
    EXPECT_TRUE(agree()) << before << "\n" << screen(app);
    app.resizeWindow(1000, 700);
    ASSERT_TRUE(waitFor([&]() { return sizeText() != before; })) << before;
    ::Sleep(500);
    app.click("terminalView");
    EXPECT_TRUE(agree()) << sizeText() << "\n" << screen(app);
}

TEST_F(TerminalGui, ClosingEndsWhatRunsAndEnterStartsAgain) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"(Start-Process ping -ArgumentList '-t','127.0.0.1' -WindowStyle Hidden -PassThru).Id | Set-Content -Encoding ascii p.tmp; ren p.tmp pid.txt");
    const fs::path pidFile = root_ / "folder" / "pid.txt";
    ASSERT_TRUE(waitFor([&]() { return fs::exists(pidFile); })) << screen(app);
    DWORD pid = 0;
    std::ifstream(pidFile) >> pid;
    HANDLE child = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
    ASSERT_NE(child, nullptr);
    EXPECT_EQ(::WaitForSingleObject(child, 0), static_cast<DWORD>(WAIT_TIMEOUT));
    run(app, L"exit 7");
    EXPECT_EQ(::WaitForSingleObject(child, 10000), static_cast<DWORD>(WAIT_OBJECT_0)) << "ends with its shell";
    ::CloseHandle(child);
    ASSERT_TRUE(waitFor([&]() { return cursor(app).muted; })) << "no shell";
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor([&]() { return !cursor(app).muted && screen(app).find("folder>") != std::string::npos; })) << screen(app);
    run(app, L"'again' + '!'");
    EXPECT_TRUE(shows(app, "\nagain!\n")) << screen(app);
    EXPECT_TRUE(app.closeWindow()) << "with the shell running";
}

TEST_F(TerminalGui, ClosingThePanelEndsTheShell) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"$PID | Set-Content -Encoding ascii p.tmp; ren p.tmp pid.txt");
    const fs::path pidFile = root_ / "folder" / "pid.txt";
    ASSERT_TRUE(waitFor([&]() { return fs::exists(pidFile); })) << screen(app);
    DWORD pid = 0;
    std::ifstream(pidFile) >> pid;
    HANDLE shell = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
    ASSERT_NE(shell, nullptr);
    // The dock's close button: at the right end of the dock's own strip above the panel.
    const guitest::ScreenRect view = app.find("terminalPanel");
    app.clickAt(POINT{static_cast<LONG>(view.x + view.w - 10), static_cast<LONG>(view.y - 12)});
    EXPECT_EQ(::WaitForSingleObject(shell, 10000), static_cast<DWORD>(WAIT_OBJECT_0));
    ::CloseHandle(shell);
    open(app);
    run(app, L"'new' + ' one'");
    EXPECT_TRUE(shows(app, "\nnew one\n")) << screen(app);
}

TEST_F(TerminalGui, SelectsWithTheMouseAndCopies) {
    ClipboardKeeper clipboard;
    if (!clipboard.usable) {
        GTEST_SKIP() << "the clipboard holds something other than text, which this test would lose";
    }
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"cls; 'alpha C:/dir/file.txt(12) omega'; 'second line'");
    const std::string first = "alpha C:/dir/file.txt(12) omega";
    ASSERT_TRUE(shows(app, "\nsecond line\n")) << screen(app);

    app.drag(place(app, first, 6.1), place(app, "second line", 5.9));
    EXPECT_EQ(selection(app), "C:/dir/file.txt(12) omega\nsecond");
    app.key('C', true);
    EXPECT_EQ(ClipboardKeeper::text(), L"C:/dir/file.txt(12) omega\r\nsecond");
    EXPECT_EQ(selection(app), "") << "copying ends it, so the next Ctrl+C is the program's";

    app.doubleClickAt(place(app, first, 10.5));
    EXPECT_EQ(selection(app), "C:/dir/file.txt") << "a path is one word";
    app.clickAt(place(app, first, 10.5));
    EXPECT_EQ(selection(app), first) << "a third click takes the line";
    app.key('C', true, true);
    EXPECT_EQ(ClipboardKeeper::text(), L"alpha C:/dir/file.txt(12) omega")
        << "selected: \"" << selection(app) << "\" status: " << app.property("statusMessage", "text");

    ::Sleep(::GetDoubleClickTime() + 100);
    app.drag(place(app, first, 0.1), place(app, first, 5.0));
    EXPECT_EQ(selection(app), "alpha");
    app.key(VK_ESCAPE);
    EXPECT_EQ(selection(app), "");
    app.drag(place(app, first, 0.1), place(app, first, 5.0));
    app.chooseContextMenuItem(place(app, first, 3.0), "Copy");
    EXPECT_EQ(ClipboardKeeper::text(), L"alpha");

    ClipboardKeeper::set(L"'pas' + 'ted'\r\n");
    app.key('V', true);
    EXPECT_TRUE(shows(app, "\npasted\n")) << screen(app);
}

TEST_F(TerminalGui, ABusyClipboardKeepsTheSelection) {
    ClipboardKeeper clipboard;
    if (!clipboard.usable) {
        GTEST_SKIP() << "the clipboard holds something other than text, which this test would lose";
    }
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"cls; 'copy me'; 'second line'");
    ASSERT_TRUE(shows(app, "\nsecond line\n")) << screen(app);
    app.drag(place(app, "copy me", 0.1), place(app, "copy me", 7.0));
    ASSERT_EQ(selection(app), "copy me");
    {
        const ClipboardKeeper::Hold hold;
        ASSERT_TRUE(hold.held);
        app.key('C', true);
        EXPECT_TRUE(waitFor([&]() { return app.property("statusMessage", "text").find("Not copied") != std::string::npos; }))
            << app.property("statusMessage", "text");
        EXPECT_EQ(selection(app), "copy me");
        EXPECT_EQ(screen(app).find("^C"), std::string::npos) << "not sent to the shell";
    }
    app.key('C', true);
    EXPECT_EQ(ClipboardKeeper::text(), L"copy me");
    EXPECT_EQ(selection(app), "");
}

TEST_F(TerminalGui, ASelectionStaysOnItsTextWhileOutputComes) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"cls; 'pick me'; 1..60 | % { Start-Sleep -Milliseconds 60; \"tick $_\" }; 'all' + 'done'");
    ASSERT_TRUE(shows(app, "\ntick 1\n") || shows(app, "tick 1\n")) << screen(app);
    app.drag(place(app, "pick me", 0.1), place(app, "pick me", 7.0));
    EXPECT_EQ(selection(app), "pick me");
    ASSERT_TRUE(shows(app, "alldone\n")) << screen(app);
    EXPECT_EQ(screen(app).find("pick me\n"), std::string::npos) << "scrolled away";
    EXPECT_EQ(selection(app), "pick me");
}

TEST_F(TerminalGui, OutputDuringADragIsFollowedAfterIt) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"cls; 'pick me'; 1..40 | % { Start-Sleep -Milliseconds 100; \"tick $_\" }; 'all' + 'done'");
    ASSERT_TRUE(shows(app, "tick 1\n")) << screen(app);
    app.dragAndDrop(place(app, "pick me", 0.1), place(app, "pick me", 7.0));   // slowly: lines scroll in meanwhile
    EXPECT_EQ(selection(app), "pick me");
    EXPECT_TRUE(shows(app, "alldone\n")) << screen(app);
}

TEST_F(TerminalGui, DraggingPastTheTopScrollsAndSelectsOn) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"cls; 1..100 | % { \"row $_\" }");
    ASSERT_TRUE(shows(app, "\nrow 100\n")) << screen(app);
    const std::string before = screen(app);
    const guitest::ScreenRect view = app.find("terminalView");
    const POINT from = place(app, "row 100", 7.0);
    const LONG left = place(app, "row 100", 0.1).x;
    app.dragAndDrop(from, POINT{left, static_cast<LONG>(view.y - 60)});   // slowly: it spends a while above the panel
    const std::string selected = selection(app);
    ASSERT_GE(selected.size(), 7u);
    EXPECT_EQ(selected.rfind("row ", 0), 0u) << selected;
    EXPECT_EQ(selected.substr(selected.size() - 7), "row 100");
    EXPECT_EQ(before.find(selected.substr(0, selected.find('\n')) + "\n"), std::string::npos) << "starts above what was in view:\n" << selected;
    app.type(L"#");
    EXPECT_EQ(selection(app), "") << "typing ends it";
    EXPECT_TRUE(shows(app, "\nrow 100\n")) << screen(app);
}

TEST_F(TerminalGui, AFilePlaceOpensThere) {
    fs::create_directories(root_ / "folder" / "sub dir");
    std::ofstream(root_ / "folder" / "sub dir" / "deep.txt") << "1\n2\n3\n4\n";
    std::ofstream(root_ / "folder" / "code.cpp") << "int a;\nint b;\nint wanted;\nint d;\n";
    std::ofstream(root_ / "outside.cpp") << "int no;\n";
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    const std::string absolute = (root_ / "folder" / "code.cpp").string() + "(2,5): error C1: x";
    const std::string outside = (root_ / "outside.cpp").string() + "(1): error";
    std::ofstream(root_ / "folder" / "out.log") << "code.cpp(3,5): warning\n" << absolute << "\n" << outside << "\nmissing.cpp(1): error\n";
    run(app, L"cls; cat out.log; cd 'sub dir'");
    ASSERT_TRUE(shows(app, "sub dir>")) << screen(app);
    run(app, L"'deep' + '.txt:4'");
    ASSERT_TRUE(shows(app, "\ndeep.txt:4\n")) << screen(app);

    app.hoverAt(place(app, "deep.txt:4", 2.5));
    EXPECT_EQ(link(app), "deep.txt:4 -> deep.txt|4,0") << "from the directory in the prompt";
    app.hoverAt(place(app, absolute, 1.5));
    EXPECT_EQ(link(app), absolute.substr(0, absolute.find(": error")) + " -> code.cpp|2,5");
    app.hoverAt(place(app, outside, 1.5));
    EXPECT_EQ(link(app), "") << "not under the open folder";
    app.hoverAt(place(app, "missing.cpp(1): error", 1.5));
    EXPECT_EQ(link(app), "");
    app.hoverAt(place(app, "code.cpp(3,5): warning", 18.5));
    EXPECT_EQ(link(app), "") << "beside it";

    // A click only selects; Ctrl+click opens, with the caret there.
    const POINT at = place(app, "code.cpp(3,5): warning", 2.5);
    app.clickAt(at);
    EXPECT_EQ(app.focusedName(), "terminalView");
    app.modifiedClickAt(at, true, false, false);
    ASSERT_TRUE(waitFor([&]() {
        try {
            return app.textOf("cppEditorText").find("int wanted;") != std::string::npos;
        } catch (const std::exception&) {
            return false;
        }
    }));
    app.type(L"X");
    EXPECT_NE(app.textOf("cppEditorText").find("int Xwanted;"), std::string::npos) << app.textOf("cppEditorText");
    app.key('Z', true);   // no question about unsaved changes at the end

    app.chooseContextMenuItem(place(app, absolute, 1.5), "Open code.cpp, Line 2");
    ::Sleep(500);
    app.type(L"Y");
    EXPECT_NE(app.textOf("cppEditorText").find("int Yb;"), std::string::npos) << app.textOf("cppEditorText");
    app.key('Z', true);
}

namespace {

// "PowerShell *,Command Prompt": the tabs, the selected one marked.
std::string tabsOf(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items("terminalTabs")) {
        if (item.kind == "tab") {
            out += (out.empty() ? "" : ",") + item.text + (item.selected ? " *" : "");
        }
    }
    return out;
}

guitest::DrawnItem stripPart(guitest::App& app, const std::string& kind, const std::string& label = {}) {
    for (const guitest::DrawnItem& item : app.items("terminalTabs")) {
        if (item.kind == kind && item.text == label) {
            return item;
        }
    }
    throw std::runtime_error("no " + kind + " '" + label + "' in the strip");
}

} // namespace

// An editor is a window of its own: the keys must leave it.
TEST_F(TerminalGui, OpenedFromAnEditorItGetsTheKeys) {
    std::ofstream(root_ / "folder" / "code.cpp", std::ios::binary) << "int kept;\n";
    guitest::App app(CODETOOLS_EXE, arguments());
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor([&]() {
        try {
            app.findRow("explorerTree", "code.cpp");
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }));
    app.doubleClickRow("explorerTree", "code.cpp");
    ASSERT_TRUE(waitFor([&]() {
        try {
            return app.textOf("cppEditorText") == "int kept;\n";
        } catch (const std::exception&) {
            return false;
        }
    }));
    app.click("cppEditorText");
    open(app);
    ASSERT_FALSE(HasFatalFailure());
    run(app, L"echo \"$(6*7)-keys\"");
    EXPECT_TRUE(shows(app, "\n42-keys\n")) << screen(app);
    EXPECT_EQ(app.textOf("cppEditorText"), "int kept;\n");
}

TEST_F(TerminalGui, TabsHaveTheirOwnShells) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    EXPECT_EQ(tabsOf(app), "PowerShell *");
    run(app, L"$mine = 'first'; $PID | Set-Content -Encoding ascii p.tmp; ren p.tmp pid.txt");
    const fs::path pidFile = root_ / "folder" / "pid.txt";
    ASSERT_TRUE(waitFor([&]() { return fs::exists(pidFile); })) << screen(app);
    DWORD pid = 0;
    std::ifstream(pidFile) >> pid;
    HANDLE shell = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
    ASSERT_NE(shell, nullptr);

    app.clickAt(stripPart(app, "new").center());
    ASSERT_TRUE(waitFor([&]() { return tabsOf(app) == "PowerShell,PowerShell 2 *"; })) << tabsOf(app);
    ASSERT_TRUE(shows(app, "folder>")) << screen(app);
    run(app, L"\"[$mine]\"");
    EXPECT_TRUE(shows(app, "\n[]\n")) << screen(app);

    app.clickAt(stripPart(app, "profiles").center(), true, false);
    app.choosePopupItem("Command Prompt");
    ASSERT_TRUE(waitFor([&]() { return tabsOf(app) == "PowerShell,PowerShell 2,Command Prompt *"; })) << tabsOf(app);
    ASSERT_TRUE(shows(app, "folder>")) << screen(app);
    run(app, L"echo %ComSpec%");
    EXPECT_TRUE(shows(app, "cmd.exe\n")) << screen(app);

    // Ctrl+Page Down goes on to the first; its shell is as it was, and the keys go to it.
    app.key(VK_NEXT, true);
    EXPECT_EQ(tabsOf(app), "PowerShell *,PowerShell 2,Command Prompt");
    run(app, L"\"[$mine]\"");
    EXPECT_TRUE(shows(app, "\n[first]\n")) << screen(app);

    // Closing one ends its shell only.
    app.clickAt(stripPart(app, "close", "PowerShell").center());
    EXPECT_EQ(::WaitForSingleObject(shell, 10000), static_cast<DWORD>(WAIT_OBJECT_0));
    ::CloseHandle(shell);
    ASSERT_TRUE(waitFor([&]() { return tabsOf(app) == "PowerShell 2 *,Command Prompt"; })) << tabsOf(app);
    run(app, L"'still ' + 'here'");
    EXPECT_TRUE(shows(app, "\nstill here\n")) << screen(app);

    // The last one's close puts the panel away; it comes back with a new shell.
    app.clickAt(stripPart(app, "close", "PowerShell 2").center());
    ASSERT_TRUE(waitFor([&]() { return tabsOf(app) == "Command Prompt *"; })) << tabsOf(app);
    app.clickAt(stripPart(app, "close", "Command Prompt").center());
    ASSERT_TRUE(waitFor([&]() { return cursor(app).muted; }));
    open(app);
    EXPECT_EQ(tabsOf(app), "PowerShell *");
}

TEST_F(TerminalGui, ProfilesComeFromTheSettings) {
    std::ofstream(root_ / "settings.json5") << "{ terminal: { profiles: \"Greeter = cmd /k echo hel^lo; Nothing = no-such-program-here; Developer PowerShell\" } }";
    guitest::App app(CODETOOLS_EXE, arguments());
    app.chooseMenuItem("menuBar", "View", "Terminal");
    ASSERT_TRUE(shows(app, "hello\n")) << screen(app);
    EXPECT_EQ(tabsOf(app), "Greeter *");

    app.clickAt(stripPart(app, "profiles").center(), true, false);
    app.choosePopupItem("Nothing");
    ASSERT_TRUE(waitFor([&]() { return cursor(app).text.find("not found") != std::string::npos; })) << cursor(app).text;

    app.clickAt(stripPart(app, "profiles").center(), true, false);
    app.choosePopupItem("Developer PowerShell");
    ASSERT_TRUE(waitFor([&]() { return screen(app).find("folder>") != std::string::npos; }, std::chrono::seconds(60)))
        << cursor(app).text << screen(app);
    run(app, L"(Get-Command cl).Name + ' ' + $env:VSCMD_ARG_TGT_ARCH");
    EXPECT_TRUE(shows(app, "\ncl.exe x64\n")) << screen(app);
}

TEST_F(TerminalGui, FindGoesThroughTheScrollback) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"cls; 1..300 | % { if ($_ % 100 -eq 0) { \"Needle $_\" } else { \"row $_\" } }");
    ASSERT_TRUE(shows(app, "\nNeedle 300\n")) << screen(app);
    const auto count = [&]() { return app.items("terminalFindBar").front().text; };
    const auto match = [&]() {
        for (const guitest::DrawnItem& item : app.items("terminalView")) {
            if (item.kind == "match") {
                return item.text + "@" + item.detail;
            }
        }
        return std::string();
    };
    const auto button = [&](const std::string& kind) {
        for (const guitest::DrawnItem& item : app.items("terminalFindBar")) {
            if (item.kind == kind) {
                app.clickAt(item.center());
                return;
            }
        }
        FAIL() << kind;
    };

    app.key('F', true, true);
    EXPECT_EQ(app.focusedName(), "terminalFindText");
    EXPECT_EQ(app.textOf("terminalFindText"), "");
    app.type(L"needle 2");
    EXPECT_EQ(count(), "1 of 1");
    EXPECT_EQ(match(), "Needle 200@0") << "scrolled to";
    app.key('A', true);
    app.type(L"needle ");
    EXPECT_EQ(count(), "2 of 3") << "stays where it is";
    app.key(VK_RETURN);
    EXPECT_EQ(match(), "Needle 100@0") << "Enter goes up";
    app.key(VK_RETURN, false, true);
    app.key(VK_DOWN);
    EXPECT_EQ(match(), "Needle 300@0");
    EXPECT_EQ(count(), "3 of 3");
    button("down");
    EXPECT_EQ(count(), "1 of 3") << "around";
    button("case");
    EXPECT_EQ(count(), "None");
    button("case");
    EXPECT_EQ(count(), "1 of 3") << "the one in view";

    // Escape gives the keyboard back, and nothing typed for find reached the shell. New output is found too.
    app.key(VK_ESCAPE);
    EXPECT_EQ(app.focusedName(), "terminalView");
    EXPECT_EQ(match(), "");
    run(app, L"Start-Sleep 1; 'one ' + 'needle more'");
    app.key('F', true, true);
    ASSERT_TRUE(waitFor([&]() { return count() == "4" || count().find("of 4") != std::string::npos; })) << count() << "\n" << screen(app);
    app.key(VK_ESCAPE);
    ASSERT_TRUE(shows(app, "\none needle more\n")) << screen(app);
    app.drag(place(app, "one needle more", 0.1), place(app, "one needle more", 3.0));
    app.chooseContextMenuItem(place(app, "one needle more", 8.0), "Find...");
    EXPECT_EQ(app.textOf("terminalFindText"), "one") << "the selection";
}
