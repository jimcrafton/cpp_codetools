#pragma once

#include <profile/usage.h>
#include <profile/usagehistory.h>

#include <newui/models.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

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

        enum class How
        {
            Run,
            Debug    // from when the debugger had it: it may have run before
        };

        // Something that happened, on the time axis.
        struct Mark
        {
            enum class Kind
            {
                Breakpoint,
                Exception,      // a trap too
                Output,         // a line in Output's Program tab; `line` counts from the run's start, 0 first
                ConsoleOutput   // a line in the Debug panel's console
            };
            Clock::time_point at;
            Kind kind = Kind::Breakpoint;
            std::string text;   // kMostMarkText at most
            std::string file;   // a stop's place; empty without source
            std::size_t line = 0;
        };
        static constexpr std::size_t kMostMarks = 1000;
        static constexpr std::size_t kMostMarkText = 200;   // bytes

        // Stopped by the debugger.
        struct Pause
        {
            Clock::time_point from;
            std::optional<Clock::time_point> to;   // empty: it still is
        };
        static constexpr std::size_t kMostPauses = 1000;
        static constexpr std::chrono::milliseconds kShortestRun{ 250 };   // a shorter one between two pauses, such as a step, is part of them

        // Forgets the run before. `capacity`: UsageHistory's.
        void begin(const std::string& name, std::uint64_t pid, Clock::time_point at, std::size_t capacity = profile::UsageHistory::kDefaultCapacity,
                   How how = How::Run);
        // Points still on their way when the program ended count too.
        void add(const profile::UsagePoint& point);
        // `goesOn`: the debugger has let go of it.
        void end(Clock::time_point at, bool goesOn = false);
        void pause(Clock::time_point at);
        void resume(Clock::time_point at);
        // Also for one that has just ended. Past kMostMarks they are only counted.
        void addMark(Mark mark);

        State state() const { return state_; }
        How how() const { return how_; }
        bool letGo() const { return letGo_; }
        bool paused() const { return !pauses_.empty() && !pauses_.back().to; }
        bool pausedAt(Clock::time_point time) const;
        const std::vector<Pause>& pauses() const { return pauses_; }   // by time
        const std::vector<Mark>& marks() const { return marks_; }      // by time
        std::size_t marksLeftOut() const { return marksLeftOut_; }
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
        void joinPauses();

        State state_ = State::None;
        std::string name_;
        std::uint64_t pid_ = 0;
        Clock::time_point started_;
        Clock::time_point ended_;
        profile::UsageHistory history_;
        std::optional<profile::UsagePoint> latest_;
        How how_ = How::Run;
        bool letGo_ = false;
        std::vector<Pause> pauses_;
        std::vector<Mark> marks_;
        std::size_t marksLeftOut_ = 0;
    };
}
