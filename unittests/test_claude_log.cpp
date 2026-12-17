// MessageLog: the Claude message log's entries, from the sidecar's events and the IDE's own lines.

#include <claudepanel/message_log.h>

#include <gtest/gtest.h>

#include <string>

namespace {

class ClaudeLog : public ::testing::Test {
protected:
    using Log = claudepanel::MessageLog;
    using Source = Log::Source;

    static constexpr const char* kToken = "sk-ant-oat01-FAKE-TOKEN-abc_123";

    static Log::Clock::time_point at(int seconds) {
        return Log::Clock::from_time_t(1765000000) + std::chrono::seconds(seconds);
    }

    // As SidecarHost delivers a received line: parsed.
    static claudepanel::SidecarEvent received(const std::string& line) {
        auto message = std::make_shared<mcp::JsonReply>();
        EXPECT_FALSE(json5::from_string(line, message->doc())) << line;
        const json5::value type = mcp::jget(message->doc(), "type");
        return {type.is_string() ? type.get_c_str() : "", line, message};
    }

    // As SidecarHost reports a line it wrote, or its stderr: the line only.
    static claudepanel::SidecarEvent raw(const std::string& type, const std::string& line) {
        return {type, line, nullptr};
    }

    static bool has(const std::string& text, const std::string& needle) {
        return text.find(needle) != std::string::npos;
    }

    Log log;
};

} // namespace

TEST_F(ClaudeLog, EachDirectionIsTold) {
    log.onEvent(raw("host.sent", R"({"type":"prompt","conversationId":"c1","text":"fix the build"})"), at(0));
    log.onEvent(received(R"({"type":"turnFinished","conversationId":"c1","stopReason":"completed"})"), at(1));
    log.onEvent(received(R"({"type":"log","direction":"in","kind":"AssistantMessage","data":{"content":[{"text":"hi"}]}})"), at(2));
    log.onEvent(raw("host.stderr", "Traceback (most recent call last):"), at(3));
    log.onEvent(received(R"({"type":"log","direction":"in","kind":"engineStderr","data":{"text":"engine says"}})"), at(4));
    log.onEvent(received(R"({"type":"host.exited","code":0,"expected":true})"), at(5));
    ASSERT_EQ(log.entries().size(), 6u);

    const auto& e = log.entries();
    EXPECT_EQ(e[0].source, Source::ToSidecar);
    EXPECT_EQ(e[0].kind, "prompt");
    EXPECT_EQ(e[0].summary, "fix the build");
    EXPECT_EQ(e[1].source, Source::FromSidecar);
    EXPECT_EQ(e[1].summary, "stop reason: completed");
    EXPECT_EQ(e[2].source, Source::Sdk);
    EXPECT_EQ(e[2].kind, "in AssistantMessage");
    EXPECT_TRUE(has(e[2].detail, "\"content\"")) << e[2].detail;
    EXPECT_TRUE(has(e[2].detail, "\n")) << "the detail is indented JSON";
    EXPECT_EQ(e[3].source, Source::Stderr);
    EXPECT_EQ(e[3].summary, "Traceback (most recent call last):");
    EXPECT_EQ(e[4].source, Source::Stderr);
    EXPECT_EQ(e[4].summary, "engine says");
    EXPECT_EQ(e[5].source, Source::Host);
    EXPECT_EQ(e[5].kind, "host.exited");
    EXPECT_EQ(e[0].number, 1u);
    EXPECT_EQ(e[5].number, 6u);
    EXPECT_EQ(Log::timeText(at(0) + std::chrono::milliseconds(7)).substr(8), ".007");
}

TEST_F(ClaudeLog, StreamingIsLoggedButHiddenUntilAskedFor) {
    log.onEvent(received(R"({"type":"delta","conversationId":"c1","text":"Hel"})"), at(0));
    log.onEvent(received(R"({"type":"message","conversationId":"c1","content":[]})"), at(1));
    Log::Filter filter;
    ASSERT_EQ(log.filtered(filter).size(), 1u);
    EXPECT_EQ(log.filtered(filter)[0]->kind, "message");
    filter.shown[static_cast<std::size_t>(Source::Stream)] = true;
    EXPECT_EQ(log.filtered(filter).size(), 2u);
    EXPECT_EQ(log.entries()[0].source, Source::Stream);
    EXPECT_EQ(log.entries()[0].summary, "Hel");
}

TEST_F(ClaudeLog, TheTextFilterIsCaseBlindAndLooksInTheDetail) {
    log.onEvent(received(R"({"type":"tool","conversationId":"c1","toolUseId":"t1","name":"mcp__codetools__read_document","input":{"path":"D:/p/Main.cpp"}})"), at(0));
    log.onEvent(received(R"({"type":"turnFinished","stopReason":"completed"})"), at(1));
    Log::Filter filter;
    filter.text = "MAIN.CPP";
    ASSERT_EQ(log.filtered(filter).size(), 1u);
    EXPECT_TRUE(has(log.filtered(filter)[0]->summary, "mcp__codetools__read_document {\"path\":\"D:/p/Main.cpp\"}"))
        << log.filtered(filter)[0]->summary;
    filter.text = "toolUseId";   // only in the detail
    EXPECT_EQ(log.filtered(filter).size(), 1u);
    filter.text = "nowhere";
    EXPECT_TRUE(log.filtered(filter).empty());
}

TEST_F(ClaudeLog, ALineThatIsNotJsonIsKeptAsItCame) {
    log.onEvent(raw("host.sent", "not json {"), at(0));
    ASSERT_EQ(log.entries().size(), 1u);
    EXPECT_EQ(log.entries()[0].source, Source::ToSidecar);
    EXPECT_EQ(log.entries()[0].detail, "not json {");
}

TEST_F(ClaudeLog, TheOldestGoPastTheLimitAndClearKeepsCounting) {
    for (std::size_t i = 0; i < Log::kMaxEntries + 5; ++i) {
        log.onEvent(received(R"({"type":"turnFinished","stopReason":"completed"})"), at(0));
    }
    EXPECT_EQ(log.entries().size(), Log::kMaxEntries);
    EXPECT_EQ(log.dropped(), 5u);
    EXPECT_EQ(log.entries().front().number, 6u);
    EXPECT_EQ(log.find(5), nullptr);
    ASSERT_NE(log.find(6), nullptr);
    EXPECT_EQ(log.find(Log::kMaxEntries + 5)->number, Log::kMaxEntries + 5);
    EXPECT_EQ(log.find(Log::kMaxEntries + 6), nullptr);

    log.clear();
    EXPECT_TRUE(log.entries().empty());
    EXPECT_EQ(log.dropped(), 0u);
    log.onEvent(received(R"({"type":"started","conversationId":"c2"})"), at(1));
    EXPECT_EQ(log.entries().front().number, Log::kMaxEntries + 6);
}

TEST_F(ClaudeLog, LongMessagesAreCutWithANote) {
    const std::string text(Log::kMaxDetailBytes + 100, 'x');
    log.onEvent(raw("host.sent", "{\"type\":\"prompt\",\"text\":\"" + text + "\"}"), at(0));
    const Log::Entry& entry = log.entries().front();
    EXPECT_LE(entry.summary.size(), Log::kMaxSummaryChars + 3);
    EXPECT_TRUE(has(entry.summary, "...")) << entry.summary;
    EXPECT_TRUE(has(entry.detail, "more bytes not kept")) << entry.detail.substr(entry.detail.size() - 100);
    EXPECT_LT(entry.detail.size(), Log::kMaxDetailBytes + 100);

    log.onEvent(raw("host.sent", "{\"type\":\"prompt\",\"text\":\"two\\nlines\"}"), at(1));
    EXPECT_EQ(log.entries().back().summary, "two lines");
}

TEST_F(ClaudeLog, ATokenNeverReachesTheLog) {
    log.onEvent(raw("host.sent", std::string(R"({"type":"prompt","text":"my key is )") + kToken + "\"}"), at(0));
    log.onEvent(raw("host.stderr", std::string("Authorization: Bearer ") + kToken), at(1));
    log.addMcpCall("read_output", std::string("{\"x\":\"") + kToken + "\"}", "{}", false, at(2));
    for (const Log::Entry& e : log.entries()) {
        EXPECT_FALSE(has(e.summary, "FAKE-TOKEN")) << e.summary;
        EXPECT_FALSE(has(e.detail, "FAKE-TOKEN")) << e.detail;
        EXPECT_TRUE(has(e.summary + e.detail, "[token hidden]")) << e.summary;
    }
    EXPECT_EQ(Log::redacted("a sk-ant-x-1 b sk-ant-y"), "a [token hidden] b [token hidden]");
}

TEST_F(ClaudeLog, AnIdeToolCallShowsItsArgumentsAndAnswer) {
    log.addMcpCall("read_document", R"({"path":"D:/p/a.cpp"})", R"({"content":[{"type":"text","text":"int x;"}]})", false, at(0));
    log.addMcpCall("build", R"({})", R"({"ok":false,"error":"no preset"})", true, at(1));
    ASSERT_EQ(log.entries().size(), 2u);
    const Log::Entry& read = log.entries()[0];
    EXPECT_EQ(read.source, Source::Mcp);
    EXPECT_EQ(read.kind, "read_document");
    EXPECT_EQ(read.summary, R"({"path":"D:/p/a.cpp"})");
    EXPECT_TRUE(has(read.detail, "arguments:")) << read.detail;
    EXPECT_TRUE(has(read.detail, "answer:")) << read.detail;
    EXPECT_TRUE(has(read.detail, "int x;")) << read.detail;
    EXPECT_EQ(log.entries()[1].kind, "build (failed)");
}
