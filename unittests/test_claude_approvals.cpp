// Approvals: which tool calls the Claude panel asks about, and the queue of cards.

#include <claudepanel/approvals.h>

#include <gtest/gtest.h>

#include <string>

namespace {

class ClaudeApprovals : public ::testing::Test {
protected:
    using A = claudepanel::Approvals;

    static A::Request request(const std::string& id, const std::string& tool, bool outside = false, bool safe = false) {
        A::Request r;
        r.id = id;
        r.tool = tool;
        r.summary = tool + " {}";
        r.inputJson = "{}";
        r.outsideFolder = outside;
        r.commandSafe = safe;
        return r;
    }

    static A::Rule rule(const std::string& tool, bool outside = false, bool safe = false) {
        return A::decide(request("x", tool, outside, safe)).rule;
    }

    static std::string ide(const char* tool) { return std::string(A::kIdePrefix) + tool; }

    A approvals;
    std::string reason;
};

} // namespace

TEST_F(ClaudeApprovals, TheRulesFollowThePlan) {
    for (const char* tool : {"usage_report", "read_document", "edit_document", "save_document", "cmake_add_source", "build_cancel",
                             "debug_stack", "debug_evaluate", "designer_state", "designer_classes", "designer_edit",
                             "designer_wire", "designer_create_controller", "class_find", "class_info", "class_relations",
                             "class_edit", "diagram_edit", "find_references", "rename_symbol", "workspace_symbols", "search_files", "new_file", "project_templates"}) {
        EXPECT_EQ(rule(ide(tool)), A::Rule::Allow) << tool;
    }
    // The IDE's own bar asks about these when it must: no second question from the panel.
    for (const char* tool : {"open_folder", "close_document", "debug_attach", "debug_open_dump", "run_script", "add_target", "new_project",
                             "terminal_run", "terminal_output", "terminal_cancel", "git_status", "git_diff", "git_log", "git_blame", "git_commit",
                             "profile_list", "profile_report"}) {
        EXPECT_EQ(rule(ide(tool)), A::Rule::Allow) << tool;
    }
    for (const char* tool : {"build_select", "build_configure", "build_run"}) {
        EXPECT_EQ(A::decide(request("x", ide(tool))).group, A::kBuildGroup) << tool;
    }
    for (const char* tool : {"debug_launch", "debug_continue", "debug_step_over", "debug_set_breakpoint", "profile_start", "profile_stop"}) {
        const A::Decision d = A::decide(request("x", ide(tool)));
        EXPECT_EQ(d.rule, A::Rule::AskOnce) << tool;
        EXPECT_EQ(d.group, A::kDebugGroup) << tool;
    }
    EXPECT_EQ(rule(ide("run_command")), A::Rule::AskEachTime);
    EXPECT_EQ(rule(ide("run_command"), false, true), A::Rule::Allow) << "a command marked safe for MCP";
    EXPECT_EQ(rule(ide("debug_write_memory")), A::Rule::AskEachTime);
    EXPECT_EQ(rule(ide("some_new_tool")), A::Rule::AskEachTime) << "an IDE tool not on the list is asked about";
    EXPECT_EQ(rule("debug_launch"), A::Rule::Deny) << "only the IDE's server, by its prefix";
    EXPECT_EQ(rule("mcp__other__build_run"), A::Rule::Deny);
    EXPECT_EQ(rule("Bash"), A::Rule::Deny);
    EXPECT_EQ(rule("Read", true), A::Rule::AskEachTime);
    EXPECT_EQ(rule("Read"), A::Rule::Deny) << "a read under the folder never needs asking";
    // The IDE's own file readers, outside the folder: asked like Read (the sidecar's path gate sends these).
    EXPECT_EQ(rule(ide("open_document"), true), A::Rule::AskEachTime);
    EXPECT_EQ(rule(ide("read_document"), true), A::Rule::AskEachTime);
    EXPECT_EQ(rule(ide("debug_source"), true), A::Rule::AskEachTime);
    A::Request open = request("x", ide("open_document"), true);
    open.rule = A::Rule::AskEachTime;
    EXPECT_EQ(A::title(open), "Claude wants to open a file outside the open folder");
    EXPECT_TRUE(A::offersConversation(open));
}

TEST_F(ClaudeApprovals, AllowingForTheConversationCoversTheGroupUntilANewConversation) {
    EXPECT_EQ(approvals.onApprove(request("1", ide("build_run")), reason), A::Action::Ask);
    ASSERT_NE(approvals.current(), nullptr);
    EXPECT_TRUE(A::offersConversation(*approvals.current()));
    EXPECT_TRUE(approvals.answer("1", A::Answer::AllowForConversation));
    EXPECT_EQ(approvals.current(), nullptr);

    EXPECT_EQ(approvals.onApprove(request("2", ide("build_configure")), reason), A::Action::Allow);
    EXPECT_EQ(reason, "allowed for this conversation");
    EXPECT_EQ(approvals.onApprove(request("3", ide("debug_launch")), reason), A::Action::Ask) << "another group asks";
    approvals.newConversation();
    EXPECT_EQ(approvals.current(), nullptr);
    EXPECT_EQ(approvals.onApprove(request("4", ide("build_run")), reason), A::Action::Ask);
}

TEST_F(ClaudeApprovals, AllowOnceAndDenyRememberNothing) {
    approvals.onApprove(request("1", ide("build_run")), reason);
    EXPECT_TRUE(approvals.answer("1", A::Answer::AllowOnce));
    EXPECT_EQ(approvals.onApprove(request("2", ide("build_run")), reason), A::Action::Ask);
    EXPECT_TRUE(approvals.answer("2", A::Answer::Deny));
    EXPECT_EQ(approvals.onApprove(request("3", ide("build_run")), reason), A::Action::Ask);
    EXPECT_FALSE(approvals.answer("2", A::Answer::AllowOnce)) << "answered already";
}

TEST_F(ClaudeApprovals, AskedEveryTimeNeverOffersTheConversation) {
    approvals.onApprove(request("1", ide("run_command")), reason);
    ASSERT_NE(approvals.current(), nullptr);
    EXPECT_FALSE(A::offersConversation(*approvals.current()));
    // A conversation answer to a card that does not offer it is only "once".
    EXPECT_TRUE(approvals.answer("1", A::Answer::AllowForConversation));
    EXPECT_EQ(approvals.onApprove(request("2", ide("run_command")), reason), A::Action::Ask);
    EXPECT_EQ(A::scope(*approvals.current()), "Asked every time.");
    EXPECT_EQ(A::detail(*approvals.current()), "run_command {}");

    approvals.clearQueue();
    approvals.onApprove(request("3", "Read", true), reason);
    EXPECT_TRUE(A::offersConversation(*approvals.current())) << "outside the folder: the sidecar keeps those paths";
    EXPECT_EQ(A::title(*approvals.current()), "Claude wants to read outside the open folder");
}

TEST_F(ClaudeApprovals, TheQueueShowsTheOldestAndLetsTimedOutOnesGo) {
    approvals.onApprove(request("1", ide("build_run")), reason);
    approvals.onApprove(request("2", ide("debug_launch")), reason);
    approvals.onApprove(request("3", ide("run_command")), reason);
    EXPECT_EQ(approvals.waiting().size(), 3u);
    EXPECT_EQ(approvals.current()->id, "1");
    EXPECT_TRUE(approvals.remove("2"));
    EXPECT_FALSE(approvals.remove("2"));
    EXPECT_TRUE(approvals.answer("1", A::Answer::Deny));
    EXPECT_EQ(approvals.current()->id, "3");
    approvals.clearQueue();
    EXPECT_EQ(approvals.current(), nullptr);
}

TEST_F(ClaudeApprovals, AlwaysAllowedGroupsComeFromTheSettingsAndOutliveTheConversation) {
    approvals.setAlwaysAllowed(" debug ,nonsense,, run_command");
    EXPECT_EQ(A::groupsText(approvals.alwaysAllowed()), "debug") << "only the known groups";
    EXPECT_EQ(approvals.onApprove(request("1", ide("debug_launch")), reason), A::Action::Allow);
    EXPECT_EQ(reason, "always allowed (you)");

    EXPECT_EQ(approvals.onApprove(request("2", ide("build_run")), reason), A::Action::Ask);
    EXPECT_TRUE(A::offersAlways(*approvals.current()));
    EXPECT_TRUE(approvals.answer("2", A::Answer::AllowAlways));
    EXPECT_EQ(A::groupsText(approvals.alwaysAllowed()), "build, debug");
    approvals.newConversation();
    EXPECT_EQ(approvals.onApprove(request("3", ide("build_configure")), reason), A::Action::Allow) << "kept past the conversation";

    // Never for what is asked every time.
    approvals.onApprove(request("4", ide("run_command")), reason);
    EXPECT_FALSE(A::offersAlways(*approvals.current()));
    approvals.answer("4", A::Answer::AllowAlways);
    EXPECT_EQ(approvals.onApprove(request("5", ide("run_command")), reason), A::Action::Ask);
    approvals.clearQueue();
    approvals.onApprove(request("6", "Read", true), reason);
    EXPECT_FALSE(A::offersAlways(*approvals.current()));
    approvals.setAlwaysAllowed("");
    EXPECT_EQ(approvals.onApprove(request("7", ide("build_run")), reason), A::Action::Ask) << "the setting removed";
}

TEST_F(ClaudeApprovals, DeniedUnaskedSaysWhy) {
    EXPECT_EQ(approvals.onApprove(request("1", "WebFetch"), reason), A::Action::Deny);
    EXPECT_EQ(reason, "This IDE does not let Claude use WebFetch.");
    EXPECT_EQ(approvals.current(), nullptr);
}

TEST_F(ClaudeApprovals, CardWords) {
    approvals.onApprove(request("1", ide("build_run")), reason);
    EXPECT_EQ(A::title(*approvals.current()), "Claude wants to build");
    EXPECT_EQ(A::scope(*approvals.current()), "Covers configuring and building; Always is for this folder, kept in your profile.");
    approvals.onApprove(request("2", ide("debug_step_over")), reason);
    EXPECT_EQ(A::title(approvals.waiting()[1]), "Claude wants to control the debugger (debug_step_over)");
}
