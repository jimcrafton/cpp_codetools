// Pauses, marks and the report of the Performance panel (docs/profiler-plan.md, US-2).

#include "../ide/profile/OutputMarks.h"
#include "../ide/profile/ProgramUsageModel.h"
#include "../ide/profile/UsageReport.h"
#include "../ide/profile/UsageText.h"

#include <mcp/json.h>

#include <gtest/gtest.h>

#include "../3rdparty/newui/unittests/testowner.h"

using codetools::AddedLines;
using codetools::LinePattern;
using codetools::ProgramUsageModel;
using namespace std::chrono_literals;

namespace {

using Clock = profile::Clock;
using Lines = std::vector<std::string>;
const Clock::time_point kStart = Clock::time_point(1000s);

profile::UsagePoint pointAt(std::chrono::milliseconds since, double cores, std::uint64_t privateBytes) {
    profile::UsagePoint point;
    point.at = kStart + since;
    point.cores = cores;
    point.privateBytes = privateBytes;
    profile::UsagePoint::Process process;
    process.pid = 4711;
    process.name = "app.exe";
    point.processes.push_back(process);
    return point;
}

ProgramUsageModel* debugged(TestOwner& owner) {
    ProgramUsageModel* model = owner.make<ProgramUsageModel>();
    model->begin("app.exe", 4711, kStart, 100, ProgramUsageModel::How::Debug);
    return model;
}

}  // namespace

TEST(UsagePauses, AStepIsPartOfThePause) {
    TestOwner owner;
    ProgramUsageModel* model = debugged(owner);
    model->resume(kStart + 1s);   // it isn't paused
    EXPECT_TRUE(model->pauses().empty());
    model->pause(kStart + 2s);
    model->pause(kStart + 3s);    // the same one
    EXPECT_TRUE(model->paused());
    model->resume(kStart + 4s);
    model->pause(kStart + 4050ms);
    EXPECT_EQ(model->pauses().size(), 1u);
    EXPECT_TRUE(model->paused());
    model->resume(kStart + 5s);
    model->pause(kStart + 6s);
    ASSERT_EQ(model->pauses().size(), 2u);
    EXPECT_EQ(model->pauses()[0].from, kStart + 2s);
    EXPECT_EQ(model->pauses()[0].to, kStart + 5s);
    EXPECT_TRUE(model->pausedAt(kStart + 3s));
    EXPECT_FALSE(model->pausedAt(kStart + 5500ms));
    EXPECT_TRUE(model->pausedAt(kStart + 9s));
    model->end(kStart + 7s);
    EXPECT_EQ(model->pauses()[1].to, kStart + 7s);
    EXPECT_FALSE(model->paused());
    model->pause(kStart + 8s);
    EXPECT_EQ(model->pauses().size(), 2u) << "it has ended";
}

TEST(UsagePauses, ManyAreJoinedAndNoneIsLost) {
    TestOwner owner;
    ProgramUsageModel* model = debugged(owner);
    const std::size_t count = 3 * ProgramUsageModel::kMostPauses;
    for (std::size_t i = 0; i < count; ++i) {
        model->pause(kStart + i * 1s);
        model->resume(kStart + i * 1s + 400ms);
    }
    EXPECT_LE(model->pauses().size(), ProgramUsageModel::kMostPauses);
    EXPECT_EQ(model->pauses().front().from, kStart);
    EXPECT_EQ(model->pauses().back().to, kStart + (count - 1) * 1s + 400ms);
    for (std::size_t i = 0; i < count; i += 100) {
        EXPECT_TRUE(model->pausedAt(kStart + i * 1s + 100ms)) << i;
    }
}

TEST(UsageMarks, AreKeptByTimeAndLimited) {
    TestOwner owner;
    ProgramUsageModel* model = owner.make<ProgramUsageModel>();
    model->addMark({ kStart, ProgramUsageModel::Mark::Kind::Output, "nothing runs", {}, 0 });
    EXPECT_TRUE(model->marks().empty());
    model->begin("app.exe", 4711, kStart);
    model->addMark({ kStart + 2s, ProgramUsageModel::Mark::Kind::Breakpoint, "second", "a.cpp", 7 });
    model->end(kStart + 3s);
    model->addMark({ kStart + 1s, ProgramUsageModel::Mark::Kind::Output, std::string(300, 'x'), {}, 4 });   // was on its way
    ASSERT_EQ(model->marks().size(), 2u);
    EXPECT_EQ(model->marks()[0].text.size(), ProgramUsageModel::kMostMarkText);
    EXPECT_EQ(model->marks()[1].text, "second");
    for (std::size_t i = 0; i < ProgramUsageModel::kMostMarks; ++i) {
        model->addMark({ kStart + 2s, ProgramUsageModel::Mark::Kind::Output, "more", {}, i });
    }
    EXPECT_EQ(model->marks().size(), ProgramUsageModel::kMostMarks);
    EXPECT_EQ(model->marksLeftOut(), 2u);
    model->begin("next.exe", 1, kStart + 9s);
    EXPECT_TRUE(model->marks().empty());
    EXPECT_EQ(model->marksLeftOut(), 0u);
}

TEST(UsageSummary, SaysWhatTheDebuggerDoes) {
    TestOwner owner;
    ProgramUsageModel* model = debugged(owner);
    model->add(pointAt(12s, 1.0, 5));
    EXPECT_EQ(model->summary(), "debugged for 12 s");
    model->pause(kStart + 13s);
    EXPECT_EQ(model->summary(), "paused, debugged for 12 s");
    model->end(kStart + 14s, true);
    EXPECT_EQ(model->summary(), "detached after 14 s");
    model->begin("app.exe", 4711, kStart, 100, ProgramUsageModel::How::Debug);
    model->add(pointAt(1s, 1.0, 5));
    model->end(kStart + 2s);
    EXPECT_EQ(model->summary(), "ended, debugged for 2 s");
}

TEST(LinePattern, FindsAnywhereInALineAndSaysWhatIsWrong) {
    std::string error;
    EXPECT_FALSE(LinePattern::of(L"", error).has_value());
    EXPECT_TRUE(error.empty());
    EXPECT_FALSE(LinePattern::of(L"(", error).has_value());
    EXPECT_FALSE(error.empty());
    const std::optional<LinePattern> pattern = LinePattern::of(L"error|load(ed|ing)", error);
    ASSERT_TRUE(pattern.has_value());
    EXPECT_TRUE(error.empty());
    EXPECT_TRUE(pattern->matches(L"12 files loaded"));
    EXPECT_FALSE(pattern->matches(L"12 files saved"));
    EXPECT_FALSE(pattern->matches(std::wstring(LinePattern::kMostChars, L' ') + L"error"));
    const std::optional<LinePattern> hard = LinePattern::of(L"(a+)+$", error);
    ASSERT_TRUE(hard.has_value());
    EXPECT_FALSE(hard->matches(std::wstring(900, L'a') + L"b")) << "too hard, and it says so soon";
}

TEST(AddedLines, TakesWholeLinesOnceAlsoWhenTheStartGoes) {
    AddedLines lines("old\n");
    EXPECT_EQ(lines.take("old\n"), Lines{});
    EXPECT_EQ(lines.take("old\none\r\ntw"), Lines{ "one" });
    EXPECT_EQ(lines.take("old\none\r\ntwo\n\nthree\n"), (Lines{ "two", "", "three" }));
    EXPECT_EQ(lines.take("two\n\nthree\nfour\n"), Lines{}) << "the last text isn't in it: nothing is known to be new";
    EXPECT_EQ(lines.take("two\n\nthree\nfour\nfive\n"), Lines{ "five" });

    std::string text;
    for (int i = 0; i < 2000; ++i) {
        text += "line " + std::to_string(i) + "\n";
    }
    AddedLines cut;
    EXPECT_EQ(cut.take(text).size(), 2000u);
    EXPECT_EQ(cut.take(text.substr(3000) + "line 2000\nli"), Lines{ "line 2000" });
    EXPECT_EQ(cut.take(text.substr(3000) + "line 2000\nline 2001\n"), Lines{ "line 2001" });
}

TEST(UsageText, CountsAndShortTexts) {
    EXPECT_EQ(codetools::countsText({ 12, 340, 20, 14 }), "12 threads, 340 handles, 20 GDI and 14 USER objects");
    EXPECT_EQ(codetools::shortened("abcdef", 6), "abcdef");
    EXPECT_EQ(codetools::shortened("abcdefg", 6), "abc...");
    EXPECT_EQ(codetools::shortened("ab\xC3\xA4" "defg", 6), "ab...") << "a character isn't cut";
}

TEST(UsageReport, HasTheNumbersTheSeriesAndTheEventsButNoProcessIds) {
    TestOwner owner;
    ProgramUsageModel* model = owner.make<ProgramUsageModel>();
    EXPECT_EQ(codetools::usageReport(*model, 10), R"({"ok":true,"state":"none"})");

    model->begin("app.exe", 4711, kStart, 1000, ProgramUsageModel::How::Debug);
    for (int i = 1; i <= 100; ++i) {   // it grows
        profile::UsagePoint point = pointAt(i * 250ms, i == 50 ? 3.0 : 1.0, static_cast<std::uint64_t>(i) * 1000);
        point.counts = profile::UsageCounts{ 4, static_cast<std::uint32_t>(i), 0, 0 };
        model->add(point);
    }
    model->pause(kStart + 24s);
    model->addMark({ kStart + 24s, ProgramUsageModel::Mark::Kind::Breakpoint, "breakpoint 1, a.cpp:7", "C:\\a.cpp", 7 });
    const std::string text = codetools::usageReport(*model, 10);
    EXPECT_EQ(text.find("4711"), std::string::npos);
    EXPECT_EQ(text.find("pid"), std::string::npos);
    mcp::JsonReply report;
    json5::from_string(text, report.doc());
    EXPECT_STREQ(report["state"].get_c_str(), "paused");
    EXPECT_TRUE(report["debugged"].get_bool(false));
    EXPECT_EQ(report["seconds"].get<double>(), 25.0);
    EXPECT_EQ(report["latest"]["privateBytes"].get<double>(), 100000.0);
    EXPECT_STREQ(report["latest"]["processes"][0]["name"].get_c_str(), "app.exe");
    EXPECT_EQ(report["peak"]["cores"].get<double>(), 3.0);
    EXPECT_EQ(report["peak"]["counts"]["handles"].get<double>(), 100.0);
    const json5::value series = report["series"];
    const std::size_t steps = json5::array_view(series).size();
    EXPECT_GE(steps, 9u);
    EXPECT_LE(steps, 10u);
    for (std::size_t i = 1; i < steps; ++i) {
        EXPECT_GT(series[i]["maxPrivateBytes"].get<double>(), series[i - 1]["maxPrivateBytes"].get<double>());
        EXPECT_GT(series[i]["mostCounts"]["handles"].get<double>(), series[i - 1]["mostCounts"]["handles"].get<double>());
    }
    EXPECT_EQ(report["pauses"][0]["from"].get<double>(), 24.0);
    EXPECT_TRUE(mcp::jget(report["pauses"][0], "to").is_null());
    EXPECT_STREQ(report["events"][0]["kind"].get_c_str(), "breakpoint");
    EXPECT_EQ(report["events"][0]["line"].get<double>(), 7.0);
}
