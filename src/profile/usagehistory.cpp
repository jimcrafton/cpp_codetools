#include <profile/usagehistory.h>

#include <algorithm>
#include <stdexcept>

namespace profile {

namespace {

std::uint32_t higher(std::uint32_t a, std::uint32_t b) {
    return a > b ? a : b;
}

} // namespace

UsageHistory::UsageHistory(std::size_t capacity) : capacity_(capacity) {
    if (capacity < 2) {
        throw std::runtime_error("UsageHistory::UsageHistory: the capacity is less than 2");
    }
}

void UsageHistory::add(const UsagePoint& point) {
    if (!entries_.empty() && point.at < entries_.back().to) {
        throw std::runtime_error("UsageHistory::add: the point is earlier than the last one");
    }
    Entry entry;
    entry.from = point.at;
    entry.to = point.at;
    entry.minCores = point.cores;
    entry.maxCores = point.cores;
    entry.minPrivateBytes = point.privateBytes;
    entry.maxPrivateBytes = point.privateBytes;
    entry.mostCounts = point.counts;
    entry.points = 1;
    if (point.privateBytes > peakPrivateBytes_) {
        peakPrivateBytes_ = point.privateBytes;
    }
    if (entries_.size() == capacity_ && entries_.back().points >= pointsPerEntry_) {
        halve();
    }
    if (!entries_.empty() && entries_.back().points < pointsPerEntry_) {
        join(entries_.back(), entry);
    } else {
        entries_.push_back(entry);
    }
}

void UsageHistory::clear() {
    entries_.clear();
    pointsPerEntry_ = 1;
    peakPrivateBytes_ = 0;
}

const UsageHistory::Entry* UsageHistory::nearest(Clock::time_point time) const {
    if (entries_.empty()) {
        return nullptr;
    }
    // The first that ends at `time` or later; the one before it may be closer.
    const auto after = std::lower_bound(entries_.begin(), entries_.end(), time,
                                        [](const Entry& entry, Clock::time_point value) { return entry.to < value; });
    if (after == entries_.end()) {
        return &entries_.back();
    }
    if (after == entries_.begin() || after->from <= time) {
        return &*after;
    }
    const auto before = after - 1;
    return time - before->to <= after->from - time ? &*before : &*after;
}

std::vector<UsageHistory::Entry> UsageHistory::thinned(Clock::time_point from, Clock::time_point to, std::size_t count) const {
    std::vector<Entry> out;
    if (count == 0 || to <= from) {
        return out;
    }
    const std::chrono::duration<double> range = to - from;
    std::size_t lastPart = 0;
    for (const Entry& entry : entries_) {
        if (entry.from < from || entry.to > to) {
            continue;
        }
        const std::chrono::duration<double> since = entry.from - from;
        std::size_t part = static_cast<std::size_t>(since / range * static_cast<double>(count));
        part = part < count ? part : count - 1;
        if (!out.empty() && part == lastPart) {
            join(out.back(), entry);
        } else {
            out.push_back(entry);
        }
        lastPart = part;
    }
    return out;
}

void UsageHistory::join(Entry& entry, const Entry& later) {
    entry.to = later.to;
    entry.minCores = later.minCores < entry.minCores ? later.minCores : entry.minCores;
    entry.maxCores = later.maxCores > entry.maxCores ? later.maxCores : entry.maxCores;
    entry.minPrivateBytes = later.minPrivateBytes < entry.minPrivateBytes ? later.minPrivateBytes : entry.minPrivateBytes;
    entry.maxPrivateBytes = later.maxPrivateBytes > entry.maxPrivateBytes ? later.maxPrivateBytes : entry.maxPrivateBytes;
    if (entry.mostCounts && later.mostCounts) {
        UsageCounts& most = *entry.mostCounts;
        most.threads = higher(most.threads, later.mostCounts->threads);
        most.handles = higher(most.handles, later.mostCounts->handles);
        most.gdiObjects = higher(most.gdiObjects, later.mostCounts->gdiObjects);
        most.userObjects = higher(most.userObjects, later.mostCounts->userObjects);
    } else if (later.mostCounts) {
        entry.mostCounts = later.mostCounts;
    }
    entry.points += later.points;
}

void UsageHistory::halve() {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < entries_.size(); i += 2) {
        Entry entry = entries_[i];
        if (i + 1 < entries_.size()) {
            join(entry, entries_[i + 1]);
        }
        entries_[kept++] = entry;   // without a partner it is filled up by the next points
    }
    entries_.resize(kept);
    pointsPerEntry_ *= 2;
}

} // namespace profile
