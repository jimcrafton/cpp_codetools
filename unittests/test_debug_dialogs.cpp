// Launch / Attach dialogs: their logic, not showModal (same approach as test_new_controller_dialog.cpp).
#include "../extension/NativeEditControls/DebugDialogs.h"
#include "../extension/NativeEditControls/TextEncoding.h"

#include <gtest/gtest.h>

#include <algorithm>

using namespace CodeToolsVsix;

TEST(CheckLaunchExe, EmptyMissingAndDirectoryAreRefused) {
    EXPECT_FALSE(checkLaunchExe("").empty());
    EXPECT_FALSE(checkLaunchExe("C:\\no\\such\\thing.exe").empty());
    EXPECT_FALSE(checkLaunchExe(std::filesystem::temp_directory_path()).empty());
    EXPECT_TRUE(checkLaunchExe("C:\\Windows\\System32\\cmd.exe").empty());
}

TEST(DebugLaunchDialogTest, ChromeComesFromTheNewuiResource) {
    DebugLaunchDialog d;
    EXPECT_NE(d.exeField(), nullptr);
    EXPECT_NE(d.argsField(), nullptr);
    EXPECT_NE(d.cwdField(), nullptr);
    EXPECT_NE(d.symbolsField(), nullptr);
    EXPECT_NE(d.hintLabel(), nullptr);
    EXPECT_NE(d.startButton(), nullptr);
    EXPECT_NE(d.cancelButton(), nullptr);
    EXPECT_NE(d.browseButton(), nullptr);
}

TEST(DebugLaunchDialogTest, StartIsGatedOnAnExistingExeAndCapturesAllFields) {
    DebugLaunchDialog d;
    d.setContext({});
    EXPECT_FALSE(d.canStart());
    EXPECT_FALSE(d.accept());
    EXPECT_FALSE(d.choice().has_value());
    EXPECT_EQ(d.hintLabel()->text(), d.hint());

    DebugLaunchChoice previous;
    previous.exe = "C:\\Windows\\System32\\cmd.exe";
    previous.args = "/c echo hi";
    previous.cwd = "C:\\Windows";
    previous.symbolPath = "C:\\syms";
    d.setContext(previous);
    EXPECT_TRUE(d.canStart());
    ASSERT_TRUE(d.accept());
    ASSERT_TRUE(d.choice().has_value());
    EXPECT_EQ(d.choice()->exe, previous.exe);
    EXPECT_EQ(d.choice()->args, previous.args);
    EXPECT_EQ(d.choice()->cwd, previous.cwd);
    EXPECT_EQ(d.choice()->symbolPath, previous.symbolPath);
}

TEST(DebugLaunchDialogTest, TypingAMissingExeUpdatesTheHint) {
    DebugLaunchDialog d;
    DebugLaunchChoice previous;
    previous.exe = "C:\\Windows\\System32\\cmd.exe";
    d.setContext(previous);
    ASSERT_TRUE(d.canStart());
    d.exeField()->setText(L"C:\\nope\\x.exe");
    EXPECT_FALSE(d.canStart());
    EXPECT_EQ(d.hint().substr(0, 2), "! ");
}

TEST(DebugAttachDialogTest, ListsProcessesFiltersAndNeedsASelection) {
    DebugAttachDialog d;
    EXPECT_NE(d.processList(), nullptr);
    EXPECT_NE(d.filterField(), nullptr);
    d.setContext("C:\\syms");
    EXPECT_FALSE(d.processes().empty());
    EXPECT_FALSE(d.canAttach());
    EXPECT_FALSE(d.accept());

    d.filterField()->setText(L"nativeeditcontrols_tests");
    ASSERT_EQ(d.processes().empty(), false);
    EXPECT_TRUE(std::all_of(d.processes().begin(), d.processes().end(), [](const auto& p) {
        return p.name.find("nativeeditcontrols_tests") != std::string::npos;
    }));

    d.selectRow(0);
    EXPECT_TRUE(d.canAttach());
    const std::uint32_t pid = d.processes()[0].pid;
    ASSERT_TRUE(d.accept());
    ASSERT_TRUE(d.choice().has_value());
    EXPECT_EQ(d.choice()->pid, pid);
    EXPECT_EQ(d.choice()->symbolPath, "C:\\syms");
}

TEST(DebugAttachDialogTest, RefilteringClearsTheSelection) {
    DebugAttachDialog d;
    d.setContext("");
    d.selectRow(0);
    ASSERT_TRUE(d.canAttach());
    d.filterField()->setText(L"no-such-process-xyz");
    EXPECT_TRUE(d.processes().empty());
    EXPECT_FALSE(d.canAttach());
}
