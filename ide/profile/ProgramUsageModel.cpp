#include "ProgramUsageModel.h"

#include "UsageText.h"

#include <algorithm>

namespace codetools
{
    void ProgramUsageModel::begin(const std::string& name, std::uint64_t pid, Clock::time_point at, std::size_t capacity)
    {
        state_ = State::Running;
        name_ = name;
        pid_ = pid;
        started_ = at;
        history_ = profile::UsageHistory(capacity);
        latest_.reset();
        onChanged(*this);
    }

    void ProgramUsageModel::add(const profile::UsagePoint& point)
    {
        if (state_ == State::None)
        {
            return;
        }
        history_.add(point);
        latest_ = point;
        std::stable_sort(latest_->processes.begin(), latest_->processes.end(),
                         [this](const profile::UsagePoint::Process& a, const profile::UsagePoint::Process& b) {
                             const bool aIsProgram = a.pid == pid_;
                             const bool bIsProgram = b.pid == pid_;
                             return aIsProgram != bIsProgram ? aIsProgram : a.startTime < b.startTime;
                         });
        onChanged(*this);
    }

    void ProgramUsageModel::end(Clock::time_point at)
    {
        if (state_ != State::Running)
        {
            return;
        }
        state_ = State::Ended;
        ended_ = at;
        onChanged(*this);
    }

    std::string ProgramUsageModel::summary() const
    {
        const auto lasted = [this](Clock::time_point to) { return durationText(std::chrono::duration_cast<std::chrono::seconds>(to - started_)); };
        switch (state_)
        {
        case State::None:
            return "Start a program with Ctrl+F5 to see its CPU and memory.";
        case State::Ended:
            return latest_ ? "ended after " + lasted(ended_) : std::string("ended before it could be measured");
        default:
            break;
        }
        if (!latest_)
        {
            return "started";
        }
        std::size_t children = 0;
        for (const profile::UsagePoint::Process& process : latest_->processes)
        {
            children += process.pid != pid_ ? 1 : 0;
        }
        return "running for " + lasted(latest_->at) +
               (children == 0 ? std::string() : ", " + std::to_string(children) + (children == 1 ? " child process" : " child processes"));
    }

    ProgramUsageModel::Clock::time_point ProgramUsageModel::to() const
    {
        const Clock::time_point least = started_ + kShortestRange;
        return latest_ && latest_->at > least ? latest_->at : least;
    }
}
