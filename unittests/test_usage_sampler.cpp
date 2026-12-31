#include <profile/usagesampler.h>

#include <gtest/gtest.h>

#include <atomic>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace profile;
using namespace std::chrono_literals;

namespace {

UsageReading readingAt(std::chrono::milliseconds at, std::chrono::milliseconds cpu, std::uint64_t privateBytes = 0) {
    UsageReading reading;
    reading.at = Clock::time_point(at);
    reading.cpuTime = cpu;
    reading.privateBytes = privateBytes;
    return reading;
}

UsageReading::Process processOf(std::uint64_t pid, std::uint64_t startTime, std::chrono::milliseconds cpu) {
    UsageReading::Process process;
    process.pid = pid;
    process.startTime = startTime;
    process.name = "p" + std::to_string(pid);
    process.cpuTime = cpu;
    process.privateBytes = pid * 10;
    process.workingSet = pid * 20;
    return process;
}

template <typename Condition>
bool waitFor(const Condition& condition) {
    const auto end = Clock::now() + 10s;
    while (Clock::now() < end) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

} // namespace

TEST(UsageMeter, TheFirstReadingIsOnlyTheBaseline) {
    UsageMeter meter;
    EXPECT_FALSE(meter.add(readingAt(1000ms, 5000ms)).has_value());
    const auto point = meter.add(readingAt(1250ms, 5250ms, 42));
    ASSERT_TRUE(point.has_value());
    EXPECT_DOUBLE_EQ(point->cores, 1.0);   // not the 5 s from before
    EXPECT_EQ(point->privateBytes, 42u);
    EXPECT_EQ(point->at, Clock::time_point(1250ms));
}

TEST(UsageMeter, CoresAreOverTheTimeThatReallyPassed) {
    UsageMeter meter;
    meter.add(readingAt(0ms, 0ms));
    EXPECT_DOUBLE_EQ(meter.add(readingAt(250ms, 450ms))->cores, 1.8);
    EXPECT_DOUBLE_EQ(meter.add(readingAt(1250ms, 950ms))->cores, 0.5);   // a late reading isn't a peak
}

TEST(UsageMeter, SkipsAReadingThatIsNotLaterAndNeverGoesNegative) {
    UsageMeter meter;
    meter.add(readingAt(100ms, 100ms));
    EXPECT_FALSE(meter.add(readingAt(100ms, 200ms)).has_value());
    EXPECT_FALSE(meter.add(readingAt(50ms, 200ms)).has_value());
    EXPECT_DOUBLE_EQ(meter.add(readingAt(200ms, 150ms))->cores, 0.5);   // from the first
    EXPECT_DOUBLE_EQ(meter.add(readingAt(300ms, 100ms))->cores, 0.0);
}

TEST(UsageMeter, FollowsEachProcessByPidAndStartTime) {
    UsageMeter meter;
    UsageReading first = readingAt(0ms, 0ms);
    first.processes = {processOf(1, 10, 1000ms), processOf(2, 11, 3000ms), processOf(3, 12, 500ms)};
    meter.add(first);
    UsageReading second = readingAt(100ms, 200ms);
    second.processes = {processOf(1, 10, 1050ms), processOf(2, 99, 20ms), processOf(4, 100, 30ms)};   // 2 is another program now, 3 ended
    const auto point = meter.add(second);
    ASSERT_TRUE(point.has_value());
    ASSERT_EQ(point->processes.size(), 3u);
    EXPECT_DOUBLE_EQ(point->processes[0].cores, 0.5);
    EXPECT_DOUBLE_EQ(point->processes[1].cores, 0.2);
    EXPECT_DOUBLE_EQ(point->processes[2].cores, 0.3);
    EXPECT_EQ(point->processes[2].name, "p4");
    EXPECT_EQ(point->processes[2].privateBytes, 40u);
    EXPECT_EQ(point->processes[2].workingSet, 80u);
    EXPECT_DOUBLE_EQ(point->cores, 2.0);   // with the ended one
}

TEST(UsageSampler, DeliversPointsAndGoesOnAfterAnEmptyReading) {
    UsageSampler sampler;
    std::atomic<int> calls{0};
    std::atomic<int> points{0};
    std::atomic<bool> right{true};
    sampler.start(
        [&]() -> std::optional<UsageReading> {
            const int call = calls++;
            if (call % 2 == 1) {
                return std::nullopt;
            }
            return readingAt(call * 100ms, call * 200ms);
        },
        [&](const UsagePoint& point) {
            right = right && point.cores > 1.999 && point.cores < 2.001;
            ++points;
        },
        1ms);
    EXPECT_TRUE(sampler.running());
    EXPECT_TRUE(waitFor([&] { return points >= 5; }));
    sampler.stop();
    EXPECT_FALSE(sampler.running());
    EXPECT_TRUE(right);
}

TEST(UsageSampler, StopWaitsForAReadingUnderWayAndNothingComesAfterIt) {
    UsageSampler sampler;
    std::atomic<int> calls{0};
    std::atomic<bool> reading{false};
    sampler.start(
        [&]() -> std::optional<UsageReading> {
            reading = true;
            std::this_thread::sleep_for(50ms);
            const int call = calls++;
            reading = false;
            return readingAt(call * 1ms, 0ms);
        },
        [](const UsagePoint&) {}, 1ms);
    ASSERT_TRUE(waitFor([&] { return reading.load(); }));
    sampler.stop();
    EXPECT_FALSE(reading);
    const int after = calls;
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(calls, after);
}

TEST(UsageSampler, StopDoesNotWaitForTheNextReading) {
    UsageSampler sampler;
    std::atomic<int> calls{0};
    sampler.start([&]() -> std::optional<UsageReading> { ++calls; return std::nullopt; }, [](const UsagePoint&) {}, 60s);
    ASSERT_TRUE(waitFor([&] { return calls > 0; }));
    const auto before = Clock::now();
    sampler.stop();
    EXPECT_LT(Clock::now() - before, 5s);
}

TEST(UsageSampler, StartsAgainWithANewBaseline) {
    UsageSampler sampler;
    sampler.stop();   // nothing to stop
    for (int run = 0; run < 2; ++run) {
        std::atomic<int> calls{0};
        std::atomic<int> points{0};
        std::atomic<bool> right{true};
        sampler.start(
            [&, run]() -> std::optional<UsageReading> {
                const int call = calls++;
                return readingAt(run * 1000000ms + call * 10ms, run * 5000000ms + call * 10ms);
            },
            [&](const UsagePoint& point) {
                right = right && point.cores > 0.999 && point.cores < 1.001;
                ++points;
            },
            1ms);
        EXPECT_TRUE(waitFor([&] { return points >= 2; }));
        sampler.stop();
        EXPECT_TRUE(right) << run;
    }
}

TEST(UsageSampler, RefusesASecondStartAndAnEmptyInterval) {
    UsageSampler sampler;
    const auto nothing = []() -> std::optional<UsageReading> { return std::nullopt; };
    EXPECT_THROW(sampler.start(nothing, [](const UsagePoint&) {}, 0ms), std::runtime_error);
    sampler.start(nothing, [](const UsagePoint&) {});
    EXPECT_THROW(sampler.start(nothing, [](const UsagePoint&) {}), std::runtime_error);
}
