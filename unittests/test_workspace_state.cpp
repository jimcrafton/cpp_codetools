// The IDE's kept state (ide/Session.h, ide/Workspace.h): the private key, the two files of a folder, and the move from
// the single session file older versions wrote.
#include <Session.h>
#include <StateFile.h>
#include <Workspace.h>

#include <newui/utils.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

struct TempFolder {
    fs::path root = fs::temp_directory_path() / ("workspace_state_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
    std::vector<fs::path> links;
    TempFolder() { fs::create_directories(project()); }
    ~TempFolder() {
        for (const fs::path& link : links) {
            ::RemoveDirectoryW(link.c_str());
        }
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    fs::path project() const { return root / "My Project"; }
    fs::path session() const { return root / "session.json5"; }
    fs::path privates() const { return root / "workspaces"; }
    Workspace workspace() const { return Workspace(project(), privates()); }
    bool junction(const fs::path& link, const fs::path& target) {
        links.push_back(link);
        return std::system(("mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul").c_str()) == 0;
    }
};

std::string textOf(const fs::path& file) {
    std::string text;
    statefile::read(file, text);
    return text;
}

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string json5Path(const fs::path& path) {
    return "\"" + path.generic_u8string() + "\"";
}

} // namespace

TEST(WorkspaceKey, CaseSeparatorsATrailingSlashAndDotsDoNotMatter) {
    TempFolder t;
    const std::string key = Workspace::key(t.project());
    std::wstring upper = t.project().wstring();
    ::CharUpperBuffW(upper.data(), DWORD(upper.size()));
    EXPECT_EQ(Workspace::key(upper), key);
    EXPECT_EQ(Workspace::key(t.project().generic_wstring()), key);
    EXPECT_EQ(Workspace::key(t.project().wstring() + L"\\"), key);
    EXPECT_EQ(Workspace::key(t.project().generic_wstring() + L"/"), key);
    EXPECT_EQ(Workspace::key(t.root / "other" / ".." / "My Project"), key);
    EXPECT_NE(Workspace::key(t.root), key);
}

TEST(WorkspaceKey, AJunctionToTheSameFolderHasTheSameKey) {
    TempFolder t;
    ASSERT_TRUE(t.junction(t.root / "link", t.project()));
    EXPECT_EQ(Workspace::key(t.root / "link"), Workspace::key(t.project()));
}

TEST(WorkspaceKey, NamesTheFolderAndIsAPlainFolderName) {
    TempFolder t;
    const std::string key = Workspace::key(t.project());
    EXPECT_EQ(key.rfind("my_project-", 0), 0u) << key;
    EXPECT_EQ(key.size(), std::string("my_project-").size() + 16);
    EXPECT_NE(Workspace::key("C:\\"), "");
    EXPECT_EQ(Workspace::key("C:\\").find_first_of(":\\/"), std::string::npos);
    // A folder of the same name elsewhere is another workspace.
    fs::create_directories(t.root / "b" / "My Project");
    EXPECT_NE(Workspace::key(t.root / "b" / "My Project"), key);
    EXPECT_EQ(Workspace::key(""), "");
}

TEST(WorkspaceFiles, TheFirstSaveMakesTheFolderAndItsGitignore) {
    TempFolder t;
    SharedState state;
    state.buildPreset = "ninja-debug";
    state.tabs.push_back({"src/main.cpp", 0, 12, 5, 3, true});
    state.launch.push_back({"app", "--fast \"a b\"", "D:/work", {"A=1", "B="}, {"data"}});
    ASSERT_TRUE(t.workspace().saveShared(state));
    EXPECT_EQ(textOf(t.project() / ".codetools" / ".gitignore"), Workspace::kGitignore);

    std::vector<std::string> notes;
    const SharedState read = t.workspace().loadShared(notes);
    EXPECT_TRUE(notes.empty());
    EXPECT_EQ(read.buildPreset, "ninja-debug");
    ASSERT_EQ(read.tabs.size(), 1u);
    EXPECT_EQ(read.tabs[0].path, "src/main.cpp");
    EXPECT_EQ(read.tabs[0].line, 12);
    EXPECT_EQ(read.tabs[0].column, 5);
    EXPECT_EQ(read.tabs[0].firstLine, 3);
    EXPECT_TRUE(read.tabs[0].active);
    ASSERT_EQ(read.launch.size(), 1u);
    EXPECT_EQ(read.launch[0].args, "--fast \"a b\"");
    EXPECT_EQ(read.launch[0].env, (std::vector<std::string>{"A=1", "B="}));
    EXPECT_EQ(read.launch[0].hostFiles, (std::vector<std::string>{"data"}));
}

TEST(WorkspaceFiles, AnExistingGitignoreIsLeftAlone) {
    TempFolder t;
    write(t.project() / ".codetools" / ".gitignore", "# the team's\n");
    ASSERT_TRUE(t.workspace().saveShared(SharedState()));
    EXPECT_EQ(textOf(t.project() / ".codetools" / ".gitignore"), "# the team's\n");
    EXPECT_TRUE(fs::exists(t.workspace().sharedFile()));
}

// A clone, or a scripts folder made by hand: the state files must not show up in git beside the scripts.
TEST(WorkspaceFiles, AFolderWithOnlyScriptsGetsTheGitignoreToo) {
    TempFolder t;
    write(t.project() / ".codetools" / "scripts" / "a.py", "pass\n");
    ASSERT_TRUE(t.workspace().saveShared(SharedState()));
    EXPECT_EQ(textOf(t.project() / ".codetools" / ".gitignore"), Workspace::kGitignore);
    fs::remove(t.project() / ".codetools" / ".gitignore");
    ASSERT_TRUE(t.workspace().saveShared(SharedState()));
    EXPECT_FALSE(fs::exists(t.project() / ".codetools" / ".gitignore")) << "taken away on purpose: it stays away";
}

TEST(WorkspaceFiles, AMissingFolderIsNotMadeAgain) {
    TempFolder t;
    EXPECT_FALSE(Workspace(t.root / "gone", t.privates()).saveShared(SharedState()));
    EXPECT_FALSE(fs::exists(t.root / "gone"));
}

TEST(WorkspaceFiles, PermissionsInTheSharedFileAreIgnoredAndNamedOnce) {
    TempFolder t;
    write(t.workspace().sharedFile(), R"({ buildPreset: "p", mcpApprovedReads: ["C:/secret.txt"], claude: { alwaysAllow: "build, debug" }, )"
                                          R"(claudeAlwaysAllowCommands: [{ profile: "PowerShell", command: "calc" }] })");
    std::vector<std::string> notes;
    EXPECT_EQ(t.workspace().loadShared(notes).buildPreset, "p") << "the rest is used";
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_NE(notes[0].find("mcpApprovedReads"), std::string::npos) << notes[0];
    EXPECT_NE(notes[0].find("alwaysAllow"), std::string::npos) << notes[0];
    EXPECT_NE(notes[0].find("ignored"), std::string::npos) << notes[0];
    const PrivateState own = t.workspace().loadPrivate(notes);
    EXPECT_TRUE(own.mcpApprovedReads.empty());
    EXPECT_EQ(own.claudeAlwaysAllow, "");
    EXPECT_TRUE(own.claudeAlwaysAllowCommands.empty()) << "a repository can't allow a command";
    EXPECT_EQ(notes.size(), 1u);
}

TEST(WorkspaceFiles, ASharedFileThatLeadsOutsideTheFolderIsNeitherReadNorWritten) {
    TempFolder t;
    write(t.root / "elsewhere" / "workspace.json5", R"({ buildPreset: "theirs" })");
    ASSERT_TRUE(t.junction(t.project() / ".codetools", t.root / "elsewhere"));
    std::vector<std::string> notes;
    EXPECT_EQ(t.workspace().loadShared(notes).buildPreset, "");
    EXPECT_EQ(notes.size(), 1u);
    EXPECT_FALSE(t.workspace().saveShared(SharedState()));
    EXPECT_EQ(textOf(t.root / "elsewhere" / "workspace.json5"), R"({ buildPreset: "theirs" })");
}

TEST(WorkspaceFiles, ABrokenFileAndWildSizesGiveTheDefaults) {
    TempFolder t;
    write(t.workspace().sharedFile(), "{ buildPreset: ");
    std::vector<std::string> notes;
    EXPECT_EQ(t.workspace().loadShared(notes).docks.areas[int(newui::DockSide::Left)].size, SharedState::kLeftAreaSize);
    EXPECT_EQ(notes.size(), 1u);

    write(t.workspace().sharedFile(), "{ docks: { areas: [{ size: NaN }, { size: 1e30 }, { size: -5 }, { size: 300 }] } }");
    const SharedState state = t.workspace().loadShared(notes);
    for (const newui::DockState::Area& area : state.docks.areas) {
        EXPECT_GT(area.size, 0.0f);
        EXPECT_LE(area.size, SharedState::kMaxAreaSize);
    }
}

TEST(WorkspaceFiles, ThePrivateFileIsOnlyUsedForItsOwnFolder) {
    TempFolder t;
    PrivateState state;
    state.mcpApprovedReads = {"C:/x.txt"};
    state.claudeAlwaysAllow = "build";
    state.hostFolder = {"ssh me@devbox", "/home/me/project", true};
    state.claudeAlwaysAllowCommands = {{"Command Prompt", "cmake --build \"out dir\""}};
    ASSERT_TRUE(t.workspace().savePrivate(state));
    EXPECT_FALSE(fs::exists(t.project() / ".codetools")) << "nothing of it in the folder";
    std::vector<std::string> notes;
    EXPECT_EQ(t.workspace().loadPrivate(notes).claudeAlwaysAllow, "build");
    EXPECT_EQ(t.workspace().loadPrivate(notes).claudeAlwaysAllowCommands, state.claudeAlwaysAllowCommands);

    const Workspace other(t.root, t.privates());
    fs::create_directories(other.privateFile().parent_path());
    fs::copy_file(t.workspace().privateFile(), other.privateFile());
    EXPECT_EQ(t.workspace().loadPrivate(notes).hostFolder.path, "/home/me/project");
    EXPECT_TRUE(t.workspace().loadPrivate(notes).hostFolder.large);
    const PrivateState others = other.loadPrivate(notes);
    EXPECT_EQ(others.hostFolder.host, "") << "or a folder could name a host's to write into";
    EXPECT_EQ(others.claudeAlwaysAllow, "");
    EXPECT_TRUE(others.claudeAlwaysAllowCommands.empty());
    EXPECT_EQ(notes.size(), 1u);
}

// A class diagram's zoom and scroll are one user's: they go to the private file (never the shared one), by the
// diagram's path relative to the folder; views that can't be shown are dropped, and only the newest are kept.
TEST(WorkspaceFiles, DiagramViewsAreKeptPrivately) {
    TempFolder t;
    PrivateState state;
    state.diagramViews.push_back(DiagramViewState{"docs/Canvas.ctdiagram", 1.5, 40.0, -12.5});
    state.diagramViews.push_back(DiagramViewState{"Untitled.ctdiagram", 0.5, 0.0, 0.0});
    ASSERT_TRUE(t.workspace().savePrivate(state));
    ASSERT_TRUE(t.workspace().saveShared(SharedState()));
    EXPECT_EQ(textOf(t.workspace().sharedFile()).find("Canvas.ctdiagram"), std::string::npos) << "not in the shared file";
    EXPECT_NE(textOf(t.workspace().privateFile()).find("docs/Canvas.ctdiagram"), std::string::npos);

    std::vector<std::string> notes;
    const PrivateState read = t.workspace().loadPrivate(notes);
    ASSERT_EQ(read.diagramViews.size(), 2u);
    EXPECT_EQ(read.diagramViews[0].path, "docs/Canvas.ctdiagram");
    EXPECT_EQ(read.diagramViews[0].zoom, 1.5);
    EXPECT_EQ(read.diagramViews[0].scrollX, 40.0);
    EXPECT_EQ(read.diagramViews[0].scrollY, -12.5);
    EXPECT_TRUE(notes.empty());

    // Hand-edited: a zero zoom and a nameless entry go; past the limit, the oldest go.
    PrivateState wild;
    wild.diagramViews.push_back(DiagramViewState{"a.ctdiagram", 0.0, 0.0, 0.0});
    wild.diagramViews.push_back(DiagramViewState{"", 1.0, 0.0, 0.0});
    for (std::size_t i = 0; i < PrivateState::kMaxDiagramViews + 5; ++i) {
        wild.diagramViews.push_back(DiagramViewState{"d" + std::to_string(i) + ".ctdiagram", 1.0, 0.0, 0.0});
    }
    ASSERT_TRUE(t.workspace().savePrivate(wild));
    const PrivateState trimmed = t.workspace().loadPrivate(notes);
    ASSERT_EQ(trimmed.diagramViews.size(), PrivateState::kMaxDiagramViews);
    EXPECT_EQ(trimmed.diagramViews.front().path, "d5.ctdiagram");
    EXPECT_EQ(trimmed.diagramViews.back().path, "d" + std::to_string(PrivateState::kMaxDiagramViews + 4) + ".ctdiagram");
}

TEST(WorkspaceState, AMovedPanelsSideIsKept) {
    TempFolder t;
    SharedState state;
    newui::DockState::PanelState changes;
    changes.id = "changes";
    changes.side = "right";
    state.docks.panels = {changes};
    ASSERT_TRUE(t.workspace().saveShared(state));
    std::vector<std::string> notes;
    const SharedState loaded = t.workspace().loadShared(notes);
    ASSERT_EQ(loaded.docks.panels.size(), 1u);
    EXPECT_EQ(loaded.docks.panels[0].side, "right");
    // One from before panels could move.
    write(t.workspace().sharedFile(), "{ docks: { panels: [{ id: \"changes\", floating: true }] } }");
    const SharedState old = t.workspace().loadShared(notes);
    ASSERT_EQ(old.docks.panels.size(), 1u);
    EXPECT_TRUE(old.docks.panels[0].floating);
    EXPECT_EQ(old.docks.panels[0].side, "");
    EXPECT_TRUE(notes.empty());
}

TEST(SessionMigration, EachFieldGoesToItsPlace) {
    TempFolder t;
    write(t.session(), "{ left: 5, folder: " + json5Path(t.project()) +
                           ", buildPreset: \"ninja-debug\", buildTarget: \"app\", debugExe: \"C:/a.exe\", debugArgs: \"-x\", "
                           "mcpApprovedFolders: [\"C:/f\"], mcpApprovedFiles: [\"C:/w\"], mcpApprovedDumps: [\"C:/d\"], mcpApprovedReads: [\"C:/r\"], "
                           "docks: { areas: [{ size: 100 }, { size: 111 }, { size: 122 }, { size: 133 }] } }");
    Session session = Session::load(t.session());
    EXPECT_EQ(session.version, 0);
    std::vector<std::string> notes;
    ASSERT_TRUE(migrateSession(t.session(), t.privates(), session, notes));
    EXPECT_TRUE(notes.empty());
    ASSERT_TRUE(session.save(t.session()));

    const std::string kept = textOf(t.session());
    EXPECT_EQ(kept.find("debugExe"), std::string::npos) << kept;
    EXPECT_EQ(kept.find("mcpApprovedReads"), std::string::npos) << kept;
    session = Session::load(t.session());
    EXPECT_EQ(session.left, 5);
    EXPECT_EQ(session.mcpApprovedFolders, (std::vector<std::string>{"C:/f"}));
    EXPECT_EQ(session.recentFolders.size(), 1u);

    const SharedState shared = t.workspace().loadShared(notes);
    EXPECT_EQ(shared.buildPreset, "ninja-debug");
    EXPECT_EQ(shared.buildTarget, "app");
    EXPECT_EQ(shared.docks.areas[1].size, 111.0f);
    const PrivateState own = t.workspace().loadPrivate(notes);
    EXPECT_EQ(own.debugExe, "C:/a.exe");
    EXPECT_EQ(own.debugArgs, "-x");
    EXPECT_EQ(own.mcpApprovedFiles, (std::vector<std::string>{"C:/w"}));
    EXPECT_EQ(own.mcpApprovedDumps, (std::vector<std::string>{"C:/d"}));
    EXPECT_EQ(own.mcpApprovedReads, (std::vector<std::string>{"C:/r"}));
    EXPECT_TRUE(notes.empty());

    EXPECT_FALSE(migrateSession(t.session(), t.privates(), session, notes)) << "once";
}

TEST(SessionMigration, WhatTheFolderAlreadyHasIsKept) {
    TempFolder t;
    SharedState state;
    state.buildPreset = "mine";
    ASSERT_TRUE(t.workspace().saveShared(state));
    write(t.session(), "{ folder: " + json5Path(t.project()) + ", buildPreset: \"old\" }");
    Session session = Session::load(t.session());
    std::vector<std::string> notes;
    ASSERT_TRUE(migrateSession(t.session(), t.privates(), session, notes));
    EXPECT_EQ(t.workspace().loadShared(notes).buildPreset, "mine");
}

TEST(SessionMigration, AMissingFolderIsSaidAndANewSessionHasNothingToMove) {
    TempFolder t;
    Session fresh = Session::load(t.session());
    std::vector<std::string> notes;
    EXPECT_FALSE(migrateSession(t.session(), t.privates(), fresh, notes));
    EXPECT_EQ(fresh.version, Session::kVersion);

    write(t.session(), "{ folder: " + json5Path(t.root / "gone") + ", mcpApprovedReads: [\"C:/r\"] }");
    Session session = Session::load(t.session());
    ASSERT_TRUE(migrateSession(t.session(), t.privates(), session, notes));
    EXPECT_FALSE(fs::exists(t.root / "gone"));
    EXPECT_EQ(notes.size(), 1u) << "the layout had nowhere to go";
    EXPECT_EQ(Workspace(t.root / "gone", t.privates()).loadPrivate(notes).mcpApprovedReads.size(), 1u);
}

TEST(SessionRecent, NewestFirstOnceAndAtMostTen) {
    Session session;
    for (int i = 0; i < 12; ++i) {
        session.addRecent("C:\\work\\p" + std::to_string(i));
    }
    ASSERT_EQ(session.recentFolders.size(), Session::kMaxRecent);
    EXPECT_EQ(session.recentFolders.front(), "C:\\work\\p11");
    EXPECT_EQ(session.recentFolders.back(), "C:\\work\\p2");
    session.addRecent("c:/WORK/p5/");
    EXPECT_EQ(session.recentFolders.size(), Session::kMaxRecent);
    EXPECT_EQ(session.recentFolders.front(), "c:/WORK/p5/");
    EXPECT_EQ(std::count(session.recentFolders.begin(), session.recentFolders.end(), "C:\\work\\p5"), 0);
}

TEST(SessionRecent, ASessionInANonAsciiFolderIsSavedAndRead) {
    TempFolder t;
    const fs::path file = t.root / std::wstring(1, wchar_t(0x00E9)) / "session.json5";
    Session session;
    session.version = Session::kVersion;
    session.folder = "C:\\x";
    ASSERT_TRUE(session.save(file));
    EXPECT_EQ(Session::load(file).folder, "C:\\x");
}
