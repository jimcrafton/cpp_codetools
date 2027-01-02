// Policy levels (docs/ide-mcp-security.md §3): the shared names and the IDE's tool table (ide/McpPolicy).
#include "../ide/McpPolicy.h"

#include <mcp/policy.h>
#include <paths/paths.h>

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <windows.h>

using codetools::McpPolicy;
using mcp::PolicyLevel;

TEST(McpPolicy, NamesRoundTripAndAnythingElseIsRefused) {
    for (PolicyLevel level : {PolicyLevel::ReadOnly, PolicyLevel::Standard, PolicyLevel::Full}) {
        PolicyLevel parsed = PolicyLevel::Full;
        ASSERT_TRUE(mcp::parsePolicy(mcp::policyName(level), parsed));
        EXPECT_EQ(parsed, level);
    }
    PolicyLevel parsed = PolicyLevel::Standard;
    EXPECT_TRUE(mcp::parsePolicy("ReadOnly", parsed));
    EXPECT_EQ(parsed, PolicyLevel::ReadOnly);
    EXPECT_FALSE(mcp::parsePolicy("", parsed));
    EXPECT_FALSE(mcp::parsePolicy("admin", parsed));
    EXPECT_EQ(parsed, PolicyLevel::ReadOnly) << "unchanged by a failed parse";
}

TEST(McpPolicy, ReadOnlyOnlyReads) {
    for (const char* tool : {"ide_status", "list_documents", "read_document", "list_commands", "read_output", "usage_report", "build_presets",
                             "build_status", "build_output", "list_problems", "cmake_target", "debug_stack", "debug_locals"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::ReadOnly) << tool;
    }
    for (const char* tool : {"open_folder", "open_document", "edit_document", "format_document", "save_document", "close_document", "run_command",
                             "build_select", "build_configure", "build_run", "build_cancel", "cmake_add_source", "cmake_remove_source",
                             "cmake_add_link", "cmake_remove_link"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::Standard) << tool;
        EXPECT_FALSE(McpPolicy::allows(tool, PolicyLevel::ReadOnly)) << tool;
        EXPECT_TRUE(McpPolicy::allows(tool, PolicyLevel::Standard)) << tool;
    }
}

// C-6: reading the design needs no more than reading; changing it is a standard edit, asked about like edit_document.
TEST(McpPolicy, DesignerToolsReadOrEditLikeDocuments) {
    for (const char* tool : {"designer_state", "designer_classes"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::ReadOnly) << tool;
        EXPECT_FALSE(McpPolicy::asksFirst(tool)) << tool;
    }
    for (const char* tool : {"designer_edit", "designer_wire", "designer_create_controller"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::Standard) << tool;
        EXPECT_TRUE(McpPolicy::asksFirst(tool)) << "the file-change rules apply: " << tool;
    }
}

// CL-5: the class model is read-only to read; class and diagram edits are standard. class_edit changes only the open
// folder's classes (no question); diagram_edit names a file, so the file-change rules apply.
TEST(McpPolicy, ClassToolsReadOrEditLikeDocuments) {
    for (const char* tool : {"class_find", "class_info", "class_relations"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::ReadOnly) << tool;
        EXPECT_FALSE(McpPolicy::asksFirst(tool)) << tool;
    }
    EXPECT_EQ(McpPolicy::levelOf("class_edit"), PolicyLevel::Standard);
    EXPECT_FALSE(McpPolicy::asksFirst("class_edit"));
    EXPECT_EQ(McpPolicy::levelOf("diagram_edit"), PolicyLevel::Standard);
    EXPECT_TRUE(McpPolicy::asksFirst("diagram_edit"));
    EXPECT_FALSE(McpPolicy::allows("class_edit", PolicyLevel::ReadOnly));
}

// Find References reads as read_document does, Rename changes a file's as edit_document does.
TEST(McpPolicy, SymbolToolsReadAndEditLikeDocuments) {
    EXPECT_EQ(McpPolicy::levelOf("find_references"), PolicyLevel::ReadOnly);
    EXPECT_TRUE(McpPolicy::asksFirst("find_references"));   // only for a file outside the folder
    EXPECT_EQ(McpPolicy::levelOf("workspace_symbols"), PolicyLevel::ReadOnly);   // the open folder only: nothing to ask
    EXPECT_FALSE(McpPolicy::asksFirst("workspace_symbols"));
    EXPECT_EQ(McpPolicy::levelOf("search_files"), PolicyLevel::ReadOnly);
    EXPECT_FALSE(McpPolicy::asksFirst("search_files"));
    EXPECT_EQ(McpPolicy::levelOf("rename_symbol"), PolicyLevel::Standard);
    EXPECT_TRUE(McpPolicy::asksFirst("rename_symbol"));
    EXPECT_FALSE(McpPolicy::allows("rename_symbol", PolicyLevel::ReadOnly));
}

// cppdebug calls launching and stepping read-only (no memory writes); in the IDE they need standard.
TEST(McpPolicy, DebuggerRunControlNeedsStandard) {
    for (const char* tool : {"debug_launch", "debug_attach", "debug_open_dump", "debug_continue", "debug_step_over", "debug_step_into",
                             "debug_step_out", "debug_run_to", "debug_break", "debug_stop", "debug_set_breakpoint",
                             "debug_set_data_breakpoint", "debug_remove_breakpoint", "debug_enable_breakpoint"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::Standard) << tool;
    }
}

TEST(McpPolicy, AnUnknownToolNeedsFull) {
    EXPECT_EQ(McpPolicy::levelOf("delete_everything"), PolicyLevel::Full);
    EXPECT_FALSE(McpPolicy::allows("delete_everything", PolicyLevel::Standard));
    const std::string why = McpPolicy::refusal("edit_document", PolicyLevel::ReadOnly);
    EXPECT_NE(why.find("needs the standard"), std::string::npos) << why;
    EXPECT_NE(why.find("now read-only"), std::string::npos) << why;
    EXPECT_NE(why.find("settings.json5: { mcp: { policy:"), std::string::npos) << why;
}

TEST(McpPolicy, CommandsAndAskingTheUser) {
    EXPECT_FALSE(McpPolicy::allowsCommand(true, PolicyLevel::ReadOnly));
    EXPECT_TRUE(McpPolicy::allowsCommand(true, PolicyLevel::Standard));
    EXPECT_FALSE(McpPolicy::allowsCommand(false, PolicyLevel::Standard));
    EXPECT_TRUE(McpPolicy::allowsCommand(false, PolicyLevel::Full));
    EXPECT_TRUE(McpPolicy::asksUser(PolicyLevel::Standard));
    EXPECT_FALSE(McpPolicy::asksUser(PolicyLevel::Full));
    for (const char* tool : {"open_folder", "edit_document", "format_document", "save_document", "cmake_add_source", "cmake_remove_link", "close_document",
                             "debug_attach", "debug_open_dump", "debug_launch", "read_document", "open_document", "debug_source"}) {
        EXPECT_TRUE(McpPolicy::asksFirst(tool)) << tool;
    }
    for (const char* tool : {"list_documents", "build_run", "cmake_target", "debug_stop"}) {
        EXPECT_FALSE(McpPolicy::asksFirst(tool)) << tool;
    }
}

// PY-3: a script can do anything the user can, so no level, "full" included, runs one unasked.
TEST(McpPolicy, RunningAScriptAsksAtEveryLevel) {
    EXPECT_EQ(McpPolicy::levelOf("run_script"), PolicyLevel::Standard);
    EXPECT_FALSE(McpPolicy::allows("run_script", PolicyLevel::ReadOnly));
    EXPECT_TRUE(McpPolicy::asksFirst("run_script"));
    EXPECT_TRUE(McpPolicy::alwaysAsks("run_script"));
    EXPECT_FALSE(McpPolicy::alwaysAsks("debug_attach"));
    EXPECT_EQ(McpPolicy::levelOf("script_status"), PolicyLevel::ReadOnly);
    EXPECT_EQ(McpPolicy::levelOf("script_cancel"), PolicyLevel::Standard);
}

// NP-4: a new project is asked about at every level, and so is what a new target would download.
TEST(McpPolicy, CreatingFilesTargetsAndProjects) {
    for (const char* tool : {"new_file", "add_target", "new_project"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::Standard) << tool;
        EXPECT_FALSE(McpPolicy::allows(tool, PolicyLevel::ReadOnly)) << tool;
    }
    EXPECT_EQ(McpPolicy::levelOf("project_templates"), PolicyLevel::ReadOnly);
    EXPECT_FALSE(McpPolicy::asksFirst("new_file"));
    EXPECT_TRUE(McpPolicy::asksFirst("add_target"));
    EXPECT_TRUE(McpPolicy::mayQuestion("add_target"));
    EXPECT_FALSE(McpPolicy::alwaysAsks("add_target"));
    EXPECT_TRUE(McpPolicy::asksFirst("new_project"));
    EXPECT_TRUE(McpPolicy::alwaysAsks("new_project"));
}

TEST(McpPolicy, ReadingProfilesAndMakingThem) {
    for (const char* tool : {"profile_list", "profile_report"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::ReadOnly) << tool;
        EXPECT_FALSE(McpPolicy::asksFirst(tool)) << tool;
    }
    for (const char* tool : {"profile_start", "profile_stop"}) {   // as debug_launch and debug_stop
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::Standard) << tool;
        EXPECT_FALSE(McpPolicy::allows(tool, PolicyLevel::ReadOnly)) << tool;
    }
    EXPECT_FALSE(McpPolicy::allows("profile_attach", PolicyLevel::Standard)) << "not one yet";
}

TEST(McpPolicy, GitReadsAndOnlyACommitAsks) {
    for (const char* tool : {"git_status", "git_diff", "git_log", "git_blame"}) {
        EXPECT_EQ(McpPolicy::levelOf(tool), PolicyLevel::ReadOnly) << tool;
        EXPECT_FALSE(McpPolicy::asksFirst(tool)) << tool;
    }
    EXPECT_EQ(McpPolicy::levelOf("git_commit"), PolicyLevel::Standard);
    EXPECT_TRUE(McpPolicy::asksFirst("git_commit"));
    EXPECT_TRUE(McpPolicy::alwaysAsks("git_commit"));
}

// TM-3: a command too. (One the user always allows is let through by McpController, which compares it.)
TEST(McpPolicy, RunningACommandAsksAtEveryLevel) {
    EXPECT_EQ(McpPolicy::levelOf("terminal_run"), PolicyLevel::Standard);
    EXPECT_FALSE(McpPolicy::allows("terminal_run", PolicyLevel::ReadOnly));
    EXPECT_TRUE(McpPolicy::asksFirst("terminal_run"));
    EXPECT_TRUE(McpPolicy::alwaysAsks("terminal_run"));
    EXPECT_EQ(McpPolicy::levelOf("terminal_output"), PolicyLevel::ReadOnly);
    EXPECT_EQ(McpPolicy::levelOf("terminal_cancel"), PolicyLevel::Standard);
}

TEST(McpPolicy, UnderTheOpenFolderIsLexicalAndIgnoresCaseAndSeparators) {
    EXPECT_TRUE(McpPolicy::isUnder("D:/work/proj/src/a.cpp", "D:\\work\\proj"));
    EXPECT_TRUE(McpPolicy::isUnder("d:\\WORK\\Proj\\CMakeLists.txt", "D:/work/proj/"));
    EXPECT_TRUE(McpPolicy::isUnder("D:/work/proj", "D:/work/proj"));
    EXPECT_TRUE(McpPolicy::isUnder("D:/x/y.cpp", "D:/"));
    EXPECT_FALSE(McpPolicy::isUnder("D:/work/project2/a.cpp", "D:/work/proj")) << "a sibling sharing the prefix";
    EXPECT_FALSE(McpPolicy::isUnder("D:/work/proj/../other/a.cpp", "D:/work/proj"));
    EXPECT_FALSE(McpPolicy::isUnder("C:/work/proj/a.cpp", "D:/work/proj"));
    EXPECT_FALSE(McpPolicy::isUnder("proj/a.cpp", "D:/work/proj")) << "relative";
    EXPECT_FALSE(McpPolicy::isUnder("D:/work/proj/a.cpp", "")) << "no folder open";
}

namespace {
    // A temp folder with "open" (the open folder) and "elsewhere" beside it; removed afterwards.
    struct LinkFolders {
        std::filesystem::path root = std::filesystem::temp_directory_path() / ("mcp_links_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
        std::filesystem::path open = root / "open";
        std::filesystem::path elsewhere = root / "elsewhere";
        LinkFolders() {
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(open / "src");
            std::filesystem::create_directories(elsewhere);
            std::ofstream(elsewhere / "secret.txt") << "x";
        }
        ~LinkFolders() {
            std::error_code ec;
            std::filesystem::remove(open / "out", ec);   // the junction itself, not its target
            std::filesystem::remove(open / "link.txt", ec);
            std::filesystem::remove_all(root, ec);
        }
    };
}

TEST(McpPolicy, ALinkUnderTheOpenFolderThatPointsOutsideIsOutside) {
    LinkFolders f;
    const std::string folder = f.open.u8string();
    EXPECT_TRUE(McpPolicy::resolvesUnder((f.open / "src" / "new.cpp").u8string(), folder)) << "a file not created yet";
    EXPECT_FALSE(McpPolicy::resolvesUnder((f.elsewhere / "secret.txt").u8string(), folder));
    EXPECT_FALSE(McpPolicy::resolvesUnder((f.open / ".." / "elsewhere" / "secret.txt").u8string(), folder));

    // A junction (no special rights needed).
    const std::string mklink = "mklink /J \"" + (f.open / "out").string() + "\" \"" + f.elsewhere.string() + "\" >nul";
    ASSERT_EQ(std::system(mklink.c_str()), 0);
    const std::string throughJunction = (f.open / "out" / "secret.txt").u8string();
    EXPECT_TRUE(McpPolicy::isUnder(throughJunction, folder)) << "lexically it is inside";
    EXPECT_FALSE(McpPolicy::resolvesUnder(throughJunction, folder));
    EXPECT_FALSE(McpPolicy::resolvesUnder((f.open / "out" / "new.txt").u8string(), folder)) << "a new file through the junction";

    // The open folder reached through a junction is still the open folder.
    EXPECT_TRUE(McpPolicy::resolvesUnder((f.elsewhere / "secret.txt").u8string(), (f.open / "out").u8string()));

    // A file symlink needs Developer Mode or elevation.
    std::error_code ec;
    std::filesystem::create_symlink(f.elsewhere / "secret.txt", f.open / "link.txt", ec);
    if (ec) {
        GTEST_SKIP() << "no rights to create a file symlink: " << ec.message();
    }
    EXPECT_FALSE(McpPolicy::resolvesUnder((f.open / "link.txt").u8string(), folder));
}

namespace {
    // M: is a mapped network drive (paths::setDriveTypeFunction); the rest are asked of Windows.
    unsigned mappedM(wchar_t letter) {
        if (letter == L'M') {
            return DRIVE_REMOTE;
        }
        const wchar_t root[] = {letter, L':', L'\\', L'\0'};
        return ::GetDriveTypeW(root);
    }
}

// Part 2 of the symbol-path work: a mapped drive is never local, for dumps and symbol paths alike.
TEST(McpPolicy, AMappedDriveIsNotLocalForDumpsOrSymbols) {
    const paths::DriveTypeFunction previous = paths::setDriveTypeFunction(&mappedM);
    EXPECT_TRUE(McpPolicy::dumpNeedsNoQuestion("C:\\dumps\\a.dmp", {"C:\\dumps"}));
    EXPECT_FALSE(McpPolicy::dumpNeedsNoQuestion("C:\\other\\a.dmp", {"C:\\dumps"})) << "outside the folder";
    EXPECT_FALSE(McpPolicy::dumpNeedsNoQuestion("M:\\dumps\\a.dmp", {"M:\\dumps"})) << "under the folder, but on a mapped drive";
    EXPECT_FALSE(McpPolicy::dumpNeedsNoQuestion("\\\\host\\share\\a.dmp", {"\\\\host\\share"}));
    EXPECT_FALSE(McpPolicy::dumpNeedsNoQuestion("relative.dmp", {"C:\\dumps"}));
    EXPECT_FALSE(paths::SymbolPath::parse("M:\\syms").isLocal());
    EXPECT_FALSE(paths::SymbolPath::parse("srv*M:\\cache*https://msdl.microsoft.com/download/symbols").isLocal());
    EXPECT_TRUE(paths::SymbolPath::parse("srv*C:\\cache*https://msdl.microsoft.com/download/symbols").isLocal());
    paths::setDriveTypeFunction(previous);
}
