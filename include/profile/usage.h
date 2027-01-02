// profile: what running programs cost (docs/profiler-plan.md). Standard library only: whoever reads the numbers from the
// system hands them over as plain data. usage.h: a reading as the system gives it, and the point worked out from two.
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace profile {

using Clock = std::chrono::steady_clock;

// Of all its processes together.
struct UsageCounts {
    std::uint32_t threads = 0;
    std::uint32_t handles = 0;
    std::uint32_t gdiObjects = 0;
    std::uint32_t userObjects = 0;
};

// A program and everything it started, at one moment. CPU times count from each process's start.
struct UsageReading {
    struct Process {
        std::uint64_t pid = 0;
        std::uint64_t startTime = 0;   // in any unit; with the pid it names one process, as a pid can be reused
        std::string name;              // UTF-8
        std::chrono::nanoseconds cpuTime{0};
        std::uint64_t privateBytes = 0;
        std::uint64_t workingSet = 0;
    };
    Clock::time_point at;                  // when it was read
    std::chrono::nanoseconds cpuTime{0};   // of all, with the processes that have ended
    std::uint64_t privateBytes = 0;
    std::uint64_t workingSet = 0;
    std::vector<Process> processes;        // the running ones
    std::optional<UsageCounts> counts;     // when they are wanted
};

// Use between two readings. CPU is in cores in use: 1.8 is one core and most of another.
struct UsagePoint {
    struct Process {
        std::uint64_t pid = 0;
        std::uint64_t startTime = 0;
        std::string name;
        double cores = 0.0;
        std::uint64_t privateBytes = 0;
        std::uint64_t workingSet = 0;
    };
    Clock::time_point at;   // the later reading's
    double cores = 0.0;     // since the earlier one
    std::uint64_t privateBytes = 0;
    std::uint64_t workingSet = 0;
    std::vector<Process> processes;
    std::optional<UsageCounts> counts;
};

} // namespace profile
