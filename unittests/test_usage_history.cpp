#include <profile/usagehistory.h>

#include <gtest/gtest.h>

#include <stdexcept>

using namespace profile;
using namespace std::chrono_literals;

namespace {

UsagePoint pointAt(std::chrono::milliseconds at, double cores, std::uint64_t privateBytes) {
    UsagePoint point;
    point.at = Clock::time_point(at);
    point.cores = cores;
    point.privateBytes = privateBytes;
    return point;
}

} // namespace

TEST(UsageHistory, KeepsEveryPointUpToItsCapacity) {
    UsageHistory history(4);
    EXPECT_TRUE(history.empty());
    for (int i = 0; i < 4; ++i) {
        history.add(pointAt(i * 250ms, i, 100 + i));
    }
    ASSERT_EQ(history.entries().size(), 4u);
    EXPECT_EQ(history.pointsPerEntry(), 1u);
    EXPECT_EQ(history.entries()[2].from, Clock::time_point(500ms));
    EXPECT_EQ(history.entries()[2].to, Clock::time_point(500ms));
    EXPECT_DOUBLE_EQ(history.entries()[2].minCores, 2.0);
    EXPECT_DOUBLE_EQ(history.entries()[2].maxCores, 2.0);
}

TEST(UsageHistory, JoinsPairsWhenFullAndLaterPointsAlike) {
    UsageHistory history(4);
    for (int i = 0; i < 6; ++i) {
        history.add(pointAt(i * 250ms, i, 100 + i));
    }
    ASSERT_EQ(history.entries().size(), 3u);
    EXPECT_EQ(history.pointsPerEntry(), 2u);
    for (std::size_t i = 0; i < 3; ++i) {
        const UsageHistory::Entry& entry = history.entries()[i];
        EXPECT_EQ(entry.points, 2u);
        EXPECT_EQ(entry.from, Clock::time_point(static_cast<int>(i) * 500ms));
        EXPECT_EQ(entry.to, Clock::time_point(static_cast<int>(i) * 500ms + 250ms));
        EXPECT_DOUBLE_EQ(entry.minCores, static_cast<double>(2 * i));
        EXPECT_DOUBLE_EQ(entry.maxCores, static_cast<double>(2 * i + 1));
        EXPECT_EQ(entry.minPrivateBytes, 100u + 2 * i);
        EXPECT_EQ(entry.maxPrivateBytes, 101u + 2 * i);
    }
}

TEST(UsageHistory, AShortPeakAndDipOutliveAWholeDay) {
    UsageHistory history;
    const int points = 24 * 60 * 60 * 4;
    for (int i = 0; i < points; ++i) {
        const bool peak = i == 5001;
        const bool dip = i == 5002;
        history.add(pointAt(i * 250ms, peak ? 7.5 : dip ? 0.0 : 1.0, peak ? 900 : dip ? 10 : 500));
    }
    EXPECT_LE(history.entries().size(), UsageHistory::kDefaultCapacity);
    EXPECT_GE(history.entries().size(), UsageHistory::kDefaultCapacity / 2);
    double most = 0.0;
    double least = 100.0;
    std::uint64_t mostBytes = 0;
    std::uint64_t leastBytes = 1000;
    std::size_t counted = 0;
    for (std::size_t i = 0; i < history.entries().size(); ++i) {
        const UsageHistory::Entry& entry = history.entries()[i];
        most = entry.maxCores > most ? entry.maxCores : most;
        least = entry.minCores < least ? entry.minCores : least;
        mostBytes = entry.maxPrivateBytes > mostBytes ? entry.maxPrivateBytes : mostBytes;
        leastBytes = entry.minPrivateBytes < leastBytes ? entry.minPrivateBytes : leastBytes;
        counted += entry.points;
        if (i + 1 < history.entries().size()) {
            ASSERT_EQ(entry.points, history.pointsPerEntry()) << i;   // even steps
        }
    }
    EXPECT_EQ(counted, static_cast<std::size_t>(points));
    EXPECT_DOUBLE_EQ(most, 7.5);
    EXPECT_DOUBLE_EQ(least, 0.0);
    EXPECT_EQ(mostBytes, 900u);
    EXPECT_EQ(leastBytes, 10u);
    EXPECT_EQ(history.peakPrivateBytes(), 900u);
}

TEST(UsageHistory, AnOddCapacityLosesNothing) {
    UsageHistory history(3);
    for (int i = 0; i < 50; ++i) {
        history.add(pointAt(i * 1ms, i, i));
        std::size_t counted = 0;
        for (const UsageHistory::Entry& entry : history.entries()) {
            counted += entry.points;
        }
        ASSERT_EQ(counted, static_cast<std::size_t>(i + 1));
        ASSERT_LE(history.entries().size(), 3u);
        ASSERT_DOUBLE_EQ(history.entries().back().maxCores, i);
    }
}

TEST(UsageHistory, FindsTheEntryNearestToATime) {
    UsageHistory history(4);
    EXPECT_EQ(history.nearest(Clock::time_point(0ms)), nullptr);
    for (int i = 0; i < 6; ++i) {
        history.add(pointAt(1000ms + i * 100ms, i, i));   // entries 1000-1100, 1200-1300, 1400-1500
    }
    const auto indexAt = [&](std::chrono::milliseconds time) {
        return static_cast<std::size_t>(history.nearest(Clock::time_point(time)) - history.entries().data());
    };
    EXPECT_EQ(indexAt(0ms), 0u);
    EXPECT_EQ(indexAt(1050ms), 0u);
    EXPECT_EQ(indexAt(1140ms), 0u);
    EXPECT_EQ(indexAt(1160ms), 1u);
    EXPECT_EQ(indexAt(1200ms), 1u);
    EXPECT_EQ(indexAt(9000ms), 2u);
}

TEST(UsageHistory, ThinsToTheWidthOfAGraphAndKeepsThePeaks) {
    UsageHistory history;
    for (int i = 0; i < 1000; ++i) {
        history.add(pointAt(i * 10ms, i == 503 ? 9.0 : 1.0, i == 777 ? 5 : 100));
    }
    const auto thinned = history.thinned(Clock::time_point(0ms), Clock::time_point(9990ms), 100);
    ASSERT_EQ(thinned.size(), 100u);
    std::size_t counted = 0;
    double most = 0.0;
    std::uint64_t least = 1000;
    for (std::size_t i = 0; i < thinned.size(); ++i) {
        counted += thinned[i].points;
        most = thinned[i].maxCores > most ? thinned[i].maxCores : most;
        least = thinned[i].minPrivateBytes < least ? thinned[i].minPrivateBytes : least;
        if (i > 0) {
            EXPECT_GT(thinned[i].from, thinned[i - 1].to);
        }
    }
    EXPECT_EQ(counted, 1000u);
    EXPECT_DOUBLE_EQ(most, 9.0);
    EXPECT_EQ(least, 5u);
    EXPECT_EQ(history.thinned(Clock::time_point(0ms), Clock::time_point(90ms), 100).size(), 10u);   // no more than there are
    EXPECT_TRUE(history.thinned(Clock::time_point(0ms), Clock::time_point(0ms), 100).empty());
    EXPECT_TRUE(history.thinned(Clock::time_point(0ms), Clock::time_point(90ms), 0).empty());
}

TEST(UsageHistory, ClearStartsOverAndBadUseThrows) {
    UsageHistory history(2);
    for (int i = 0; i < 9; ++i) {
        history.add(pointAt(i * 1ms, 1.0, 50));
    }
    EXPECT_THROW(history.add(pointAt(0ms, 1.0, 1)), std::runtime_error);
    history.clear();
    EXPECT_TRUE(history.empty());
    EXPECT_EQ(history.peakPrivateBytes(), 0u);
    EXPECT_EQ(history.pointsPerEntry(), 1u);
    history.add(pointAt(0ms, 1.0, 1));
    EXPECT_EQ(history.entries().size(), 1u);
    EXPECT_THROW(UsageHistory(1), std::runtime_error);
}
