#pragma once

#include <profile/usage.h>
#include <profile/usagehistory.h>

#include <newui/models.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace codetools
{
    // What the Performance panel shows: the CPU and memory of the program started last, from its start on; it stays after the
    // program's end until the next start. onChanged: any of it. UI thread only.
    // Base: newui::Model. Owner: ProgramUsageController (createOwned).
    class ProgramUsageModel : public newui::Model
    {
    public:
        using Clock = profile::Clock;
        static constexpr std::chrono::seconds kShortestRange{ 10 };   // a run just started doesn't fill the axis

        enum class State
        {
            None,      // nothing was started yet
            Running,
            Ended
        };

        // Forgets the run before. `capacity`: UsageHistory's.
        void begin(const std::string& name, std::uint64_t pid, Clock::time_point at, std::size_t capacity = profile::UsageHistory::kDefaultCapacity);
        // Points still on their way when the program ended count too.
        void add(const profile::UsagePoint& point);
        void end(Clock::time_point at);

        State state() const { return state_; }
        const std::string& name() const { return name_; }
        const profile::UsageHistory& history() const { return history_; }
        // The last point, with the program's process first and then the others by start; empty before the second reading.
        const std::optional<profile::UsagePoint>& latest() const { return latest_; }
        // "running for 60 s, 1 child process"
        std::string summary() const;

        // The time axis: from the start to the last point.
        Clock::time_point from() const { return started_; }
        Clock::time_point to() const;

        std::size_t size() const override { return history_.entries().size(); }
        bool empty() const override { return history_.empty(); }

    private:
        State state_ = State::None;
        std::string name_;
        std::uint64_t pid_ = 0;
        Clock::time_point started_;
        Clock::time_point ended_;
        profile::UsageHistory history_;
        std::optional<profile::UsagePoint> latest_;
    };
}
