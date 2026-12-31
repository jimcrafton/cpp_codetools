// What the Performance panel shows: ProgramUsageModel over a run, and the numbers' texts.

#include "../ide/profile/ProgramUsageModel.h"
#include "../ide/profile/UsageText.h"

#include <gtest/gtest.h>

#include "../3rdparty/newui/unittests/testowner.h"

using codetools::ProgramUsageModel;
using namespace std::chrono_literals;

namespace {

using Clock = profile::Clock;
const Clock::time_point kStart = Clock::time_point(1000s);
constexpr std::uint64_t kMegabyte = 1u << 20;

profile::UsagePoint pointAt(std::chrono::milliseconds since, double cores, std::uint64_t privateBytes, std::vector<std::uint64_t> pids) {
    profile::UsagePoint point;
    point.at = kStart + since;
    point.cores = cores;
    point.privateBytes = privateBytes;
    for (std::size_t i = 0; i < pids.size(); ++i) {
        profile::UsagePoint::Process process;
        process.pid = pids[i];
        process.startTime = 100 - pids[i];
        point.processes.push_back(process);
    }
    return point;
}

}  // namespace

TEST(ProgramUsageModel, FollowsARunAndKeepsItUntilTheNext) {
    TestOwner owner;
    ProgramUsageModel* model = owner.make<ProgramUsageModel>();
    model->add(pointAt(0ms, 1.0, 1, {}));   // nothing runs
    model->end(kStart);
    EXPECT_EQ(model->state(), ProgramUsageModel::State::None);
    EXPECT_TRUE(model->empty());

    model->begin("photos.exe", 50, kStart);
    EXPECT_EQ(model->state(), ProgramUsageModel::State::Running);
    EXPECT_FALSE(model->latest().has_value());
    EXPECT_EQ(model->to() - model->from(), 10s);
    model->add(pointAt(250ms, 1.5, 200 * kMegabyte, { 50 }));
    EXPECT_EQ(model->summary(), "running for 0 s");
    model->add(pointAt(61s, 0.5, 100 * kMegabyte, { 60, 50, 70 }));
    EXPECT_EQ(model->summary(), "running for 1 min 1 s, 2 child processes");
    EXPECT_EQ(model->to(), kStart + 61s);
    ASSERT_EQ(model->latest()->processes.size(), 3u);
    EXPECT_EQ(model->latest()->processes[0].pid, 50u);   // the program, then by start
    EXPECT_EQ(model->latest()->processes[1].pid, 70u);
    EXPECT_EQ(model->latest()->processes[2].pid, 60u);

    model->end(kStart + 62s);
    model->add(pointAt(61500ms, 0.5, 90 * kMegabyte, { 50 }));   // was on its way
    EXPECT_EQ(model->state(), ProgramUsageModel::State::Ended);
    EXPECT_EQ(model->summary(), "ended after 1 min 2 s");
    EXPECT_EQ(model->size(), 3u);
    EXPECT_EQ(model->history().peakPrivateBytes(), 200 * kMegabyte);

    model->begin("other.exe", 51, kStart + 100s);
    EXPECT_TRUE(model->empty());
    EXPECT_EQ(model->history().peakPrivateBytes(), 0u);
    EXPECT_EQ(model->name(), "other.exe");
}

TEST(ProgramUsageModel, AProgramThatEndsAtOnceWasNotMeasured) {
    TestOwner owner;
    ProgramUsageModel* model = owner.make<ProgramUsageModel>();
    model->begin("quick.exe", 0, kStart);
    model->end(kStart + 5ms);
    EXPECT_EQ(model->summary(), "ended before it could be measured");
    EXPECT_TRUE(model->empty());
}

TEST(ProgramUsageModel, SaysEveryChange) {
    TestOwner owner;
    ProgramUsageModel* model = owner.make<ProgramUsageModel>();
    int changes = 0;
    auto connection = model->onChanged.add([&](newui::Model&) {
        ++changes;
        return newui::SyncReturn::Ignored;
    });
    model->begin("a.exe", 1, kStart);
    model->add(pointAt(1s, 1.0, 1, { 1 }));
    model->end(kStart + 2s);
    model->end(kStart + 3s);   // again: nothing
    EXPECT_EQ(changes, 3);
}

TEST(UsageText, NumbersAreShort) {
    EXPECT_EQ(codetools::coresText(1.84), "1.8");
    EXPECT_EQ(codetools::bytesText(0), "0.0 MB");
    EXPECT_EQ(codetools::bytesText(98 * kMegabyte / 10), "9.8 MB");
    EXPECT_EQ(codetools::bytesText(153 * kMegabyte), "153 MB");
    EXPECT_EQ(codetools::bytesText(1229 * kMegabyte), "1.2 GB");
    EXPECT_EQ(codetools::durationText(12s), "12 s");
    EXPECT_EQ(codetools::durationText(60s), "1 min");
    EXPECT_EQ(codetools::durationText(200s), "3 min 20 s");
    EXPECT_EQ(codetools::durationText(3900s), "1 h 5 min");
}

TEST(UsageText, AxesHaveRoundTopsAndSteps) {
    EXPECT_DOUBLE_EQ(codetools::axisTop(0.0, 1.0), 1.0);
    EXPECT_DOUBLE_EQ(codetools::axisTop(1.0, 1.0), 1.5);   // room above
    EXPECT_DOUBLE_EQ(codetools::axisTop(3.1, 1.0), 4.0);
    EXPECT_DOUBLE_EQ(codetools::axisTop(4.5, 1.0), 6.0);
    EXPECT_EQ(codetools::axisStep(10s, 10.0), 1s);
    EXPECT_EQ(codetools::axisStep(60s, 7.0), 10s);
    EXPECT_EQ(codetools::axisStep(3600s, 8.0), 600s);
    EXPECT_EQ(codetools::axisStep(36000s, 4.0), 14400s);
    EXPECT_EQ(codetools::axisStep(10s, 0.0), 10s);
}
