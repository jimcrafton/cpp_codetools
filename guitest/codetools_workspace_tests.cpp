// GUI tests of what the IDE keeps per folder (docs/ide-plan.md, I-2): tabs, carets and scrolling across a folder switch and a
// restart, File > Open Recent, and a .codetools\ that tries to bring its own permissions.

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

// Two project folders and a session of their own, removed again.
class TwoFolders {
public:
    TwoFolders() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_ws_" + std::to_string(::GetTickCount64()));
        fs::create_directories(a());
        fs::create_directories(b());
        for (const char* name : { "one.txt", "two.txt" }) {
            std::ofstream out(a() / name, std::ios::binary);
            for (int i = 1; i <= 200; ++i) {
                out << name << " line " << i << "\n";
            }
        }
        std::ofstream(b() / "other.txt", std::ios::binary) << "in b\n";
    }
    ~TwoFolders() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path a() const { return root_ / "alpha"; }
    fs::path b() const { return root_ / "beta & co"; }
    fs::path gone() const { return root_ / "gone"; }
    fs::path outside() const { return root_ / "outside.txt"; }
    fs::path session() const { return root_ / "session.json5"; }
    static std::string quoted(const fs::path& path) { return "\"" + path.generic_string() + "\""; }

private:
    fs::path root_;
};

std::string text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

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

guitest::App launch(const TwoFolders& folders, std::vector<std::string> args) {
    args.insert(args.end(), { "--session", folders.session().string(), "--no-mcp" });
    return guitest::App(CODETOOLS_EXE, args);
}

bool folderIs(guitest::App& app, const fs::path& folder) {
    return waitFor(std::chrono::seconds(20), [&]() {
        return app.property("statusFolder", "text").find(folder.filename().string()) != std::string::npos;
    });
}

bool editorShows(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find(needle) != std::string::npos; });
}

void openFile(guitest::App& app, const std::string& name) {
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", name); return true; })) << name;
    app.doubleClickRow("explorerTree", name);
    ASSERT_TRUE(editorShows(app, name + " line 1")) << name;
}

int caretLine(guitest::App& app) {
    return static_cast<int>(app.caret("cppEditorText").number("line"));
}

int caretColumn(guitest::App& app) {
    return static_cast<int>(app.caret("cppEditorText").number("column"));
}

double scrolled(guitest::App& app) {
    return app.scrollInfo("cppEditorScroll").number("vValue");
}

bool caretIs(guitest::App& app, int line, int column) {
    return waitFor(std::chrono::seconds(10), [&]() { return caretLine(app) == line && caretColumn(app) == column; });
}

std::vector<std::string> recentMenu(guitest::App& app) {
    std::vector<std::string> texts;
    for (const guitest::MenuEntry& entry : app.openSubmenu("menuBar", "File", "Open Recent")) {
        if (!entry.separator) {
            texts.push_back(entry.text + (entry.enabled ? "" : " (disabled)"));
        }
    }
    app.closeMenu(2);
    return texts;
}

} // namespace

TEST(CodetoolsWorkspaceGui, TabsAndCaretsComeBackAfterAnotherFolderAndAfterARestart) {
    TwoFolders folders;
    double scrolledTo = 0;
    {
        guitest::App app = launch(folders, { folders.a().string() });
        ASSERT_TRUE(folderIs(app, folders.a()));
        // one.txt: caret on 4:3. two.txt, the active one: caret on line 6, scrolled away from it.
        openFile(app, "one.txt");
        ASSERT_FALSE(HasFatalFailure());
        app.click("cppEditorText");
        app.key(VK_HOME, true);
        for (int i = 0; i < 3; ++i) {
            app.key(VK_DOWN);
        }
        app.key(VK_RIGHT);
        app.key(VK_RIGHT);
        ASSERT_TRUE(caretIs(app, 4, 3));
        openFile(app, "two.txt");
        ASSERT_FALSE(HasFatalFailure());
        app.click("cppEditorText");
        app.key(VK_HOME, true);
        for (int i = 0; i < 5; ++i) {
            app.key(VK_DOWN);
        }
        ASSERT_TRUE(caretIs(app, 6, 1));
        app.wheel("cppEditorText", -10);
        scrolledTo = scrolled(app);
        ASSERT_GT(scrolledTo, 100.0);
        ASSERT_TRUE(app.closeWindow());
    }
    const std::string state = text(folders.a() / ".codetools" / "workspace.json5");
    EXPECT_NE(state.find("one.txt"), std::string::npos) << state;
    EXPECT_EQ(text(folders.a() / ".codetools" / ".gitignore"), "*\n!.gitignore\n!project.json5\n!scripts/\n!scripts/**\n");
    {
        guitest::App app = launch(folders, { folders.b().string() });
        ASSERT_TRUE(folderIs(app, folders.b()));
        EXPECT_THROW(app.find("cppEditorText"), std::exception) << "B starts with no documents";

        // To A through the recent folders, then B and back again.
        for (int round = 0; round < 2; ++round) {
            app.chooseSubmenuItem("menuBar", "File", "Open Recent", folders.a().string());
            ASSERT_TRUE(folderIs(app, folders.a()));
            ASSERT_TRUE(editorShows(app, "two.txt line 1")) << "the active tab";
            EXPECT_TRUE(caretIs(app, 6, 1)) << caretLine(app) << ":" << caretColumn(app);
            EXPECT_NEAR(scrolled(app), scrolledTo, 20.0) << "the first visible line (round " << round << ")";
            app.chooseSubmenuItem("menuBar", "File", "Open Recent", folders.b().string());
            ASSERT_TRUE(folderIs(app, folders.b()));
            EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
                try {
                    app.find("cppEditorText");
                    return false;
                } catch (const std::exception&) {
                    return true;
                }
            })) << "A's documents are closed in B";
        }
        app.chooseSubmenuItem("menuBar", "File", "Open Recent", folders.a().string());
        ASSERT_TRUE(folderIs(app, folders.a()));
        ASSERT_TRUE(editorShows(app, "two.txt line 1"));
        ASSERT_TRUE(app.closeWindow());
    }
    // A restart, no folder on the command line: the last one, the same way. A document gone since is skipped, and said.
    fs::remove(folders.a() / "two.txt");
    {
        guitest::App app = launch(folders, {});
        ASSERT_TRUE(folderIs(app, folders.a()));
        ASSERT_TRUE(editorShows(app, "one.txt line 1"));
        EXPECT_TRUE(caretIs(app, 4, 3)) << caretLine(app) << ":" << caretColumn(app);
        EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
            const std::string output = app.textOf("outputText");
            return output.find("two.txt no longer exists") != std::string::npos;
        })) << app.textOf("outputText");
        ASSERT_TRUE(app.closeWindow());
    }
    // --no-restore starts with no folder, and doesn't forget the last one.
    {
        guitest::App app = launch(folders, { "--no-restore" });
        ::Sleep(1000);
        EXPECT_EQ(app.property("statusFolder", "text").find("alpha"), std::string::npos);
        ASSERT_TRUE(app.closeWindow());
    }
    EXPECT_NE(text(folders.session()).find("alpha\","), std::string::npos) << text(folders.session());
}

TEST(CodetoolsWorkspaceGui, RecentFoldersAreNewestFirstAndMissingOnesCanBeRemoved) {
    TwoFolders folders;
    const std::string gone = folders.gone().string();
    std::string goneQuoted = folders.gone().generic_string();
    std::ofstream(folders.session(), std::ios::binary) << "{ version: 1, recentFolders: [\"" << goneQuoted << "\", "
                                                       << TwoFolders::quoted(folders.b()) << "] }";
    guitest::App app = launch(folders, { folders.a().string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    EXPECT_EQ(recentMenu(app), (std::vector<std::string>{ folders.a().string(), goneQuoted + " (disabled)", folders.b().generic_string(),
                                                          "Remove Missing Folders", "Clear List" }));
    app.chooseSubmenuItem("menuBar", "File", "Open Recent", folders.b().generic_string());
    ASSERT_TRUE(folderIs(app, folders.b()));
    EXPECT_EQ(recentMenu(app), (std::vector<std::string>{ folders.b().generic_string(), folders.a().string(), goneQuoted + " (disabled)",
                                                          "Remove Missing Folders", "Clear List" }));
    app.chooseSubmenuItem("menuBar", "File", "Open Recent", "Remove Missing Folders");
    EXPECT_EQ(recentMenu(app), (std::vector<std::string>{ folders.b().generic_string(), folders.a().string(), "Remove Missing Folders (disabled)",
                                                          "Clear List" }));
    ASSERT_TRUE(app.closeWindow());
    EXPECT_EQ(text(folders.session()).find("gone"), std::string::npos);
}

TEST(CodetoolsWorkspaceGui, AFoldersOwnStateGrantsNothing) {
    TwoFolders folders;
    std::ofstream(folders.outside(), std::ios::binary) << "private\n";
    fs::create_directories(folders.a() / ".codetools");
    std::ofstream(folders.a() / ".codetools" / "workspace.json5", std::ios::binary)
        << "{ mcpApprovedReads: [" << TwoFolders::quoted(folders.outside()) << "], claude: { alwaysAllow: \"build, debug\" }, tabs: [{ path: \"one.txt\" }, "
        << "{ path: \"../outside.txt\", active: true }, { path: " << TwoFolders::quoted(folders.outside()) << " }] }";
    guitest::App app = launch(folders, { folders.a().string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    ASSERT_TRUE(editorShows(app, "one.txt line 1")) << "the rest of the file is used";
    EXPECT_EQ(app.textOf("cppEditorText").find("private"), std::string::npos) << "a document outside the folder is not opened";
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("outputText").find("permissions") != std::string::npos; }));
    const std::string output = app.textOf("outputText");
    const std::size_t said = output.find("has permissions in it (mcpApprovedReads, alwaysAllow); they are ignored");
    EXPECT_NE(said, std::string::npos) << output;
    EXPECT_EQ(output.find("has permissions in it", said + 1), std::string::npos) << "once:\n" << output;
    ASSERT_TRUE(app.closeWindow());
    EXPECT_FALSE(fs::exists(folders.a() / ".codetools" / ".gitignore")) << "the folder was there already";
    EXPECT_EQ(text(folders.a() / ".codetools" / "workspace.json5").find("pproved"), std::string::npos);
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(folders.session().parent_path() / "workspaces")) {
        EXPECT_EQ(text(entry.path()).find("outside.txt"), std::string::npos) << "and none of it became the user's own";
    }
}

namespace {

bool asks(guitest::App& app, const std::string& needle) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().find(needle) != std::string::npos; });
}

bool answered(guitest::App& app) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.messageBoxText().empty(); });
}

// Types at the start of the open document; it is unsaved from then on.
void edit(guitest::App& app, const std::wstring& added) {
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.type(added);
}

bool noDocument(guitest::App& app) {
    return waitFor(std::chrono::seconds(10), [&]() {
        try {
            app.find("cppEditorText");
            return false;
        } catch (const std::exception&) {
            return true;
        }
    });
}

} // namespace

TEST(CodetoolsWorkspaceGui, PageUpAndPageDownMoveTheViewAndTheCaret) {
    TwoFolders folders;
    guitest::App app = launch(folders, { folders.a().string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    openFile(app, "one.txt");
    ASSERT_FALSE(HasFatalFailure());
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.key(VK_DOWN);
    app.key(VK_RIGHT);
    ASSERT_TRUE(caretIs(app, 2, 2));

    app.key(VK_NEXT);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return caretLine(app) > 10; })) << caretLine(app);
    const int page = caretLine(app) - 2;
    EXPECT_EQ(caretColumn(app), 2);
    EXPECT_GT(scrolled(app), 100.0) << "the view goes too";
    app.key(VK_NEXT, false, true);   // Shift: selects
    EXPECT_TRUE(caretIs(app, 2 + 2 * page, 2)) << caretLine(app);
    app.key(VK_PRIOR);
    app.key(VK_PRIOR);
    EXPECT_TRUE(caretIs(app, 2, 2)) << caretLine(app) << ":" << caretColumn(app);
    EXPECT_NEAR(scrolled(app), 0.0, 1.0);
}

TEST(CodetoolsWorkspaceGui, ALargeFileOpensWithoutAnalysisUntilItIsTurnedOn) {
    TwoFolders folders;
    // The comment is what openFile() looks for.
    std::string code = "// large.cpp line 1\nint answer() { return 42; }\nint twice() { return 2 * answer(); }\n";
    for (std::size_t i = 0; i < 1100; ++i) {
        code += std::string(1000, ' ') + "\n";
    }
    std::ofstream(folders.a() / "large.cpp", std::ios::binary) << code;
    const fs::path settings = folders.session().parent_path() / "settings.json5";
    std::ofstream(settings) << "{ editor: { largeFileAnalysisMB: 1 } }";
    guitest::App app = launch(folders, { folders.a().string(), "--settings", settings.string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    openFile(app, "large.cpp");
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("editorNotice").visible; }));
    EXPECT_NE(app.property("editorNoticeText", "text").find("errors, completion and Go to Definition"), std::string::npos)
        << app.property("editorNoticeText", "text");

    app.clickAt(app.textPoint("cppEditorText", code.rfind("answer") + 2));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return caretLine(app) == 3; })) << caretLine(app);
    app.key(VK_F12);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.property("statusMessage", "text").find("Off for this large file") != std::string::npos; }))
        << app.property("statusMessage", "text");
    EXPECT_EQ(caretLine(app), 3);

    app.click("editorNoticeAction");   // Turn on
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("editorNotice").visible; }));
    app.clickAt(app.textPoint("cppEditorText", code.rfind("answer") + 2));
    app.key(VK_F12);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return caretLine(app) == 2; })) << caretLine(app);
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsUnsavedGui, ClosingATabWithUnsavedEditsAsks) {
    TwoFolders folders;
    const fs::path file = folders.a() / "one.txt";
    const std::string before = text(file);
    guitest::App app = launch(folders, { folders.a().string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    openFile(app, "one.txt");
    ASSERT_FALSE(HasFatalFailure());
    edit(app, L"mine ");

    // Cancel: still open, still unsaved.
    app.pressKey('W', true);
    ASSERT_TRUE(asks(app, "one.txt")) << app.messageBoxText();
    app.key(VK_ESCAPE);
    ASSERT_TRUE(answered(app));
    EXPECT_NE(app.textOf("cppEditorText").find("mine one.txt line 1"), std::string::npos);
    EXPECT_EQ(text(file), before);

    // Yes: saved, then closed.
    app.pressKey('W', true);
    ASSERT_TRUE(asks(app, "one.txt"));
    app.key('Y');
    EXPECT_TRUE(noDocument(app));
    EXPECT_EQ(text(file), "mine " + before);

    // No: closed, the file as it was.
    openFile(app, "one.txt");
    ASSERT_FALSE(HasFatalFailure());
    edit(app, L"more ");
    app.pressKey('W', true);
    ASSERT_TRUE(asks(app, "one.txt"));
    app.key('N');
    EXPECT_TRUE(noDocument(app));
    EXPECT_EQ(text(file), "mine " + before);

    // Nothing unsaved: no question.
    openFile(app, "one.txt");
    ASSERT_FALSE(HasFatalFailure());
    app.click("cppEditorText");
    app.key('W', true);
    EXPECT_TRUE(noDocument(app));
    EXPECT_EQ(app.messageBoxText(), "");
}

TEST(CodetoolsUnsavedGui, ClosingTheWindowAsksOnceAboutEveryUnsavedFile) {
    TwoFolders folders;
    const std::string one = text(folders.a() / "one.txt");
    const std::string two = text(folders.a() / "two.txt");
    guitest::App app = launch(folders, { folders.a().string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    for (const char* name : { "one.txt", "two.txt" }) {
        openFile(app, name);
        ASSERT_FALSE(HasFatalFailure());
        edit(app, L"mine ");
    }

    app.requestClose();
    ASSERT_TRUE(asks(app, "these 2 files")) << app.messageBoxText();
    EXPECT_NE(app.messageBoxText().find("one.txt"), std::string::npos);
    EXPECT_NE(app.messageBoxText().find("two.txt"), std::string::npos);
    app.key(VK_ESCAPE);
    ASSERT_TRUE(answered(app));
    EXPECT_NE(app.textOf("cppEditorText").find("mine two.txt line 1"), std::string::npos) << "cancelled: the window stays, usable";
    EXPECT_EQ(text(folders.a() / "one.txt"), one);

    // A file that cannot be written keeps the window open too.
    ASSERT_TRUE(::SetFileAttributesW((folders.a() / "one.txt").c_str(), FILE_ATTRIBUTE_READONLY));
    app.requestClose();
    ASSERT_TRUE(asks(app, "these 2 files"));
    app.pressKey('Y');
    ASSERT_TRUE(asks(app, "Couldn't save")) << app.messageBoxText() << " running " << app.running() << " one: " << text(folders.a() / "one.txt").substr(0, 20)
                                            << " two: " << text(folders.a() / "two.txt").substr(0, 20);
    EXPECT_NE(app.messageBoxText().find("one.txt"), std::string::npos);
    app.key(VK_RETURN);
    ASSERT_TRUE(answered(app));
    EXPECT_TRUE(app.running());
    EXPECT_EQ(text(folders.a() / "two.txt"), "mine " + two) << "the other one was saved";

    ASSERT_TRUE(::SetFileAttributesW((folders.a() / "one.txt").c_str(), FILE_ATTRIBUTE_NORMAL));
    app.requestClose();
    ASSERT_TRUE(asks(app, "this file")) << app.messageBoxText();
    app.pressKey('Y');
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !app.running(); }));
    EXPECT_EQ(text(folders.a() / "one.txt"), "mine " + one);
}

TEST(CodetoolsUnsavedGui, AShutdownWaitsWhileAFileHasUnsavedEdits) {
    TwoFolders folders;
    guitest::App app = launch(folders, { folders.a().string() });
    ASSERT_TRUE(folderIs(app, folders.a()));
    openFile(app, "one.txt");
    ASSERT_FALSE(HasFatalFailure());
    std::wstring reason;
    EXPECT_TRUE(app.agreesToShutdown(reason)) << "nothing unsaved";
    EXPECT_EQ(reason, L"");

    edit(app, L"mine ");
    EXPECT_FALSE(app.agreesToShutdown(reason));
    EXPECT_EQ(reason, L"1 file has unsaved edits.");
    EXPECT_EQ(app.messageBoxText(), "") << "Windows shows its own screen";
    app.cancelShutdown();
    EXPECT_NE(app.textOf("cppEditorText").find("mine one.txt line 1"), std::string::npos);

    app.key('S', true);
    EXPECT_TRUE(app.agreesToShutdown(reason)) << "saved";
    EXPECT_EQ(reason, L"");
    ASSERT_TRUE(app.closeWindow());
}
