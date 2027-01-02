// The points of one run, however long it lasts, in bounded memory.
#pragma once

#include <profile/usage.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace profile {

// Keeps every point up to `capacity`. Then neighbours are joined in pairs, and later points are joined alike, so the steps stay
// even. A joined entry has the lowest and the highest value of its points: a short peak stays.
class UsageHistory {
public:
    static constexpr std::size_t kDefaultCapacity = 4 * 60 * 60;   // an hour at 4 readings a second

    struct Entry {
        Clock::time_point from;   // its first point's time
        Clock::time_point to;     // its last one's
        double minCores = 0.0;
        double maxCores = 0.0;
        std::uint64_t minPrivateBytes = 0;
        std::uint64_t maxPrivateBytes = 0;
        std::optional<UsageCounts> mostCounts;   // each the highest
        std::size_t points = 0;   // how many it is made of
    };

    // Throws when `capacity` is less than 2.
    explicit UsageHistory(std::size_t capacity = kDefaultCapacity);

    // Points come in the order of their times (throws otherwise).
    void add(const UsagePoint& point);
    void clear();

    const std::vector<Entry>& entries() const { return entries_; }   // by time
    bool empty() const { return entries_.empty(); }
    // The entry at `time`, or the closest one; null when empty.
    const Entry* nearest(Clock::time_point time) const;
    // The entries between `from` and `to`, joined so that there is one for each of `count` equal parts at most: what a graph
    // that many pixels wide can show.
    std::vector<Entry> thinned(Clock::time_point from, Clock::time_point to, std::size_t count) const;
    // The highest sum of the private bytes of the program and its children at one moment.
    std::uint64_t peakPrivateBytes() const { return peakPrivateBytes_; }
    // How many points a full entry is made of: 1, 2, 4, ...
    std::size_t pointsPerEntry() const { return pointsPerEntry_; }

private:
    static void join(Entry& entry, const Entry& later);
    void halve();

    std::size_t capacity_;
    std::size_t pointsPerEntry_ = 1;
    std::vector<Entry> entries_;
    std::uint64_t peakPrivateBytes_ = 0;
};

} // namespace profile
