// The Claude panel's tool log on disk: one line per call, a file a day, old files pruned, file bodies not kept.

#include <claudepanel/tool_log.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
using claudepanel::ToolLog;

namespace {

class ClaudeToolLog : public ::testing::Test {
protected:
    void SetUp() override {
        folder = fs::temp_directory_path() / ("claude_tool_log_" + std::to_string(::GetTickCount64()));
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }
    static std::string read(const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    fs::path folder;
};

ToolLog::Clock::time_point at(int year, int month, int day) {
    std::tm local{};
    local.tm_year = year - 1900;
    local.tm_mon = month - 1;
    local.tm_mday = day;
    local.tm_hour = 12;
    local.tm_isdst = -1;
    return ToolLog::Clock::from_time_t(std::mktime(&local));
}

}  // namespace

TEST_F(ClaudeToolLog, ARecordIsOneLineInTheDaysFile) {
    const ToolLog log(folder);
    ToolLog::Record r;
    r.time = at(2026, 12, 16);
    r.conversation = "c1";
    r.tool = "mcp__codetools__build_run";
    r.argsJson = R"({"target":"codetools","jobs":4})";
    r.outcome = "ok";
    r.policy = "user: allow once";
    r.seconds = 12.4;
    ASSERT_TRUE(log.append(r));
    r.outcome = "denied";
    r.seconds = -1.0;
    ASSERT_TRUE(log.append(r));
    const fs::path file = folder / "tools-2026-12-16.jsonl";
    EXPECT_EQ(log.fileFor(r.time), file);
    EXPECT_EQ(read(file),
              R"({"time":"12:00:00.000","date":"2026-12-16","conversation":"c1","tool":"mcp__codetools__build_run",)"
              R"("args":{"target":"codetools","jobs":4},"outcome":"ok","seconds":12.400,"policy":"user: allow once"})"
              "\n"
              R"({"time":"12:00:00.000","date":"2026-12-16","conversation":"c1","tool":"mcp__codetools__build_run",)"
              R"("args":{"target":"codetools","jobs":4},"outcome":"denied","policy":"user: allow once"})"
              "\n");
}

TEST_F(ClaudeToolLog, FileBodiesAreKeptAsLengthAndHashAndTokensAreHidden) {
    const std::string body(500, 'x');
    const std::string args = ToolLog::shortenedArgs(R"({"path":"a.cpp","text":")" + body + R"(","n":[1,2]})");
    EXPECT_EQ(args.find(body), std::string::npos);
    EXPECT_NE(args.find(R"("text":"<500 chars, fnv1a )"), std::string::npos) << args;
    EXPECT_NE(args.find(R"("path":"a.cpp")"), std::string::npos) << args;
    EXPECT_NE(args.find(R"("n":[1,2])"), std::string::npos) << args;
    EXPECT_EQ(ToolLog::shortenedArgs(R"({"text":")" + body + R"("})"), ToolLog::shortenedArgs(R"({"text":")" + body + R"("})"));
    EXPECT_NE(ToolLog::shortenedArgs(R"({"text":")" + body + R"("})"), ToolLog::shortenedArgs(R"({"text":")" + body + R"(y"})"));
    EXPECT_EQ(ToolLog::shortenedArgs("not json"), R"("not json")");

    ToolLog::Record r;
    r.time = at(2026, 12, 16);
    r.tool = "Bash";
    r.argsJson = R"({"command":"echo sk-ant-oat01-secret"})";
    r.outcome = "denied";
    r.policy = "say \"no\"\n";
    const std::string line = ToolLog::line(r);
    EXPECT_EQ(line.find("secret"), std::string::npos) << line;
    EXPECT_NE(line.find(R"("policy":"say \"no\"\n")"), std::string::npos) << line;
}

TEST_F(ClaudeToolLog, FilesOlderThanTheKeptDaysArePruned) {
    const ToolLog log(folder);
    fs::create_directories(folder);
    for (const char* name : {"tools-2026-11-15.jsonl", "tools-2026-11-16.jsonl", "tools-2026-12-16.jsonl", "notes.txt",
                             "tools-2026-01-01.jsonl.bak"}) {
        std::ofstream(folder / name) << "x";
    }
    EXPECT_EQ(log.prune(at(2026, 12, 16)), 1);   // 30 days back is 2026-11-16: kept
    EXPECT_FALSE(fs::exists(folder / "tools-2026-11-15.jsonl"));
    for (const char* name : {"tools-2026-11-16.jsonl", "tools-2026-12-16.jsonl", "notes.txt", "tools-2026-01-01.jsonl.bak"}) {
        EXPECT_TRUE(fs::exists(folder / name)) << name;
    }
    EXPECT_EQ(ToolLog(folder / "missing").prune(at(2026, 12, 16)), 0);
}
