// ContextTracker: the Usage panel's Context tab, from the sidecar's "context" replies.

#include <claudepanel/context.h>

#include <gtest/gtest.h>

#include <string>

namespace {

class ClaudeContext : public ::testing::Test {
protected:
    static constexpr std::time_t kNow = 1765000000;
    static constexpr const char* kFullReply = R"({"type":"context","conversationId":"c1",
        "systemAppend":"You are running inside the codetools IDE.",
        "usage":{"totalTokens":45123,"maxTokens":167000,"rawMaxTokens":200000,"percentage":27.02,
            "model":"claude-test","isAutoCompactEnabled":true,"autoCompactThreshold":160000,
            "categories":[{"name":"System prompt","tokens":3100,"color":"x"},
                          {"name":"Messages","tokens":30000,"color":"y"},
                          {"name":"MCP tools","tokens":4000,"color":"z","isDeferred":true}],
            "mcpTools":[{"name":"read_document","serverName":"codetools","tokens":900,"isLoaded":true},
                        {"name":"build","serverName":"codetools","tokens":700,"isLoaded":false}],
            "memoryFiles":[{"path":"D:/p/CLAUDE.md","type":"Project","tokens":1500}],
            "agents":[],
            "messageBreakdown":{"toolCallTokens":1200,"toolResults":[1,2,3],"byKind":{"user":40}},
            "gridRows":[]}})";

    static claudepanel::SidecarEvent event(const std::string& line) {
        auto message = std::make_shared<mcp::JsonReply>();
        EXPECT_FALSE(json5::from_string(line, message->doc())) << line;
        const json5::value type = mcp::jget(message->doc(), "type");
        return {type.is_string() ? type.get_c_str() : "", line, message};
    }

    static bool has(const std::string& text, const std::string& needle) {
        return text.find(needle) != std::string::npos;
    }
};

} // namespace

TEST_F(ClaudeContext, NothingReportedSaysWhenItWillBe) {
    claudepanel::ContextTracker context;
    const std::string report = context.report();
    EXPECT_FALSE(context.hasBreakdown());
    EXPECT_TRUE(has(report, "No context reported yet")) << report;
    EXPECT_TRUE(has(report, "(not reported yet)")) << report;
    EXPECT_TRUE(has(report, "Prompt attachments: none")) << report;
}

TEST_F(ClaudeContext, AFullReplyShowsTotalsCategoriesToolsAndTheIdesSystemText) {
    claudepanel::ContextTracker context;
    context.onEvent(event(kFullReply), kNow);
    const std::string report = context.report();
    EXPECT_TRUE(context.hasBreakdown());
    EXPECT_TRUE(has(report, "Context window: 45,123 of 167,000 tokens (27.0%)")) << report;
    EXPECT_TRUE(has(report, "33,000 are held back for auto-compact")) << report;
    EXPECT_TRUE(has(report, "Model: claude-test")) << report;
    EXPECT_TRUE(has(report, "Auto-compact: on, at 160,000 tokens")) << report;
    EXPECT_TRUE(has(report, "By category (3, 37,100 tokens)")) << report;
    EXPECT_TRUE(has(report, "MCP tools: 4,000 tokens (deferred)")) << report;
    // Largest first.
    EXPECT_LT(report.find("Messages: 30,000"), report.find("System prompt: 3,100")) << report;
    EXPECT_TRUE(has(report, "codetools / build: 700 tokens (not loaded)")) << report;
    EXPECT_TRUE(has(report, "codetools / read_document: 900 tokens\n")) << report;
    EXPECT_TRUE(has(report, "D:/p/CLAUDE.md: 1,500 tokens (Project)")) << report;
    EXPECT_FALSE(has(report, "Agents")) << report;   // an empty list is left out
    EXPECT_TRUE(has(report, "toolCallTokens: 1,200")) << report;
    EXPECT_TRUE(has(report, "toolResults: 3 entries")) << report;
    EXPECT_TRUE(has(report, "byKind.user: 40")) << report;
    EXPECT_TRUE(has(report, "You are running inside the codetools IDE.")) << report;
    EXPECT_FALSE(has(report, "No context reported yet")) << report;
}

TEST_F(ClaudeContext, AFailureWithNothingKeptShowsTheReason) {
    claudepanel::ContextTracker context;
    context.onEvent(event(R"({"type":"context","error":"No conversation is running yet.","systemAppend":"S"})"), kNow);
    const std::string report = context.report();
    EXPECT_TRUE(has(report, "Could not read the context")) << report;
    EXPECT_TRUE(has(report, "No conversation is running yet.")) << report;
    EXPECT_FALSE(has(report, "No context reported yet")) << report;
    EXPECT_FALSE(has(report, "Showing the last breakdown")) << report;
    EXPECT_TRUE(has(report, "  S\n")) << report;
}

TEST_F(ClaudeContext, AFailureKeepsTheLastBreakdownAndAGoodReplyClearsIt) {
    claudepanel::ContextTracker context;
    context.onEvent(event(kFullReply), kNow);
    context.onEvent(event(R"({"type":"context","error":"engine gone"})"), kNow + 5);
    std::string report = context.report();
    EXPECT_TRUE(has(report, "engine gone")) << report;
    EXPECT_TRUE(has(report, "Showing the last breakdown read.")) << report;
    EXPECT_TRUE(has(report, "45,123")) << report;
    EXPECT_TRUE(has(report, "You are running inside the codetools IDE.")) << report;   // kept from the first

    context.onEvent(event(kFullReply), kNow + 10);
    report = context.report();
    EXPECT_FALSE(has(report, "engine gone")) << report;
}

TEST_F(ClaudeContext, ANewConversationMarksTheOldBreakdown) {
    claudepanel::ContextTracker context;
    context.onEvent(event(kFullReply), kNow);
    context.onEvent(event(R"({"type":"started","conversationId":"c2"})"), kNow + 1);
    EXPECT_TRUE(has(context.report(), "(the last conversation; a new one has started)")) << context.report();
    context.onEvent(event(kFullReply), kNow + 2);
    EXPECT_FALSE(has(context.report(), "the last conversation")) << context.report();
}

TEST_F(ClaudeContext, ALongListStopsAtTheLimit) {
    std::string tools;
    const std::size_t count = claudepanel::ContextTracker::kMaxListed + 3;
    for (std::size_t i = 0; i < count; ++i) {
        tools += std::string(i == 0 ? "" : ",") + R"({"name":"t)" + std::to_string(i) + R"(","tokens":1})";
    }
    claudepanel::ContextTracker context;
    context.onEvent(event(R"({"type":"context","usage":{"totalTokens":1,"maxTokens":2,"mcpTools":[)" + tools + "]}}"),
                    kNow);
    EXPECT_TRUE(has(context.report(), "... and 3 more")) << context.report();
}

TEST_F(ClaudeContext, OddShapesDoNotBreakTheReport) {
    claudepanel::ContextTracker context;
    context.onEvent(event(R"({"type":"context","usage":{"categories":"no","mcpTools":[1,"x",null],
        "messageBreakdown":5,"percentage":"high"}})"), kNow);
    const std::string report = context.report();
    EXPECT_TRUE(has(report, "Context window: 0 of 0 tokens\n")) << report;
    EXPECT_FALSE(has(report, "MCP tools")) << report;

    context.onEvent(event(R"({"type":"context"})"), kNow);   // neither usage nor error
    EXPECT_TRUE(has(context.report(), "had no breakdown")) << context.report();
    context.onEvent(event(R"({"type":"rateLimit","window":"five_hour"})"), kNow);   // not ours: ignored
    EXPECT_TRUE(context.hasBreakdown());
}
