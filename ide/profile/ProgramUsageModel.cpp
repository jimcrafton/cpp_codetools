#include "ProgramUsageModel.h"

#include "UsageText.h"

#include <algorithm>
#include <utility>

namespace codetools
{
    void ProgramUsageModel::begin(const std::string& name, std::uint64_t pid, Clock::time_point at, std::size_t capacity, How how)
    {
        state_ = State::Running;
        name_ = name;
        pid_ = pid;
        started_ = at;
        history_ = profile::UsageHistory(capacity);
        latest_.reset();
        how_ = how;
        letGo_ = false;
        pauses_.clear();
        marks_.clear();
        marksLeftOut_ = 0;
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

    void ProgramUsageModel::end(Clock::time_point at, bool goesOn)
    {
        if (state_ != State::Running)
        {
            return;
        }
        state_ = State::Ended;
        ended_ = at;
        letGo_ = goesOn;
        if (paused())
        {
            pauses_.back().to = at;
        }
        onChanged(*this);
    }

    void ProgramUsageModel::pause(Clock::time_point at)
    {
        if (state_ != State::Running || paused())
        {
            return;
        }
        if (!pauses_.empty() && at - *pauses_.back().to < kShortestRun)
        {
            pauses_.back().to.reset();
        }
        else
        {
            pauses_.push_back({ at, std::nullopt });
            joinPauses();
        }
        onChanged(*this);
    }

    void ProgramUsageModel::resume(Clock::time_point at)
    {
        if (state_ == State::Running && paused())
        {
            pauses_.back().to = at;
            onChanged(*this);
        }
    }

    // Too many: those closest to each other become one.
    void ProgramUsageModel::joinPauses()
    {
        for (Clock::duration gap = 2 * kShortestRun; pauses_.size() > kMostPauses; gap *= 2)
        {
            std::size_t last = 0;
            for (std::size_t i = 1; i < pauses_.size(); ++i)
            {
                if (pauses_[i].from - *pauses_[last].to < gap)
                {
                    pauses_[last].to = pauses_[i].to;
                }
                else
                {
                    pauses_[++last] = pauses_[i];
                }
            }
            pauses_.resize(last + 1);
        }
    }

    bool ProgramUsageModel::pausedAt(Clock::time_point time) const
    {
        return std::any_of(pauses_.begin(), pauses_.end(), [time](const Pause& pause) { return pause.from <= time && (!pause.to || time < *pause.to); });
    }

    void ProgramUsageModel::addMark(Mark mark)
    {
        if (state_ == State::None)
        {
            return;
        }
        if (marks_.size() >= kMostMarks)
        {
            ++marksLeftOut_;
            return;
        }
        mark.text = shortened(mark.text, kMostMarkText);
        const auto after = std::upper_bound(marks_.begin(), marks_.end(), mark.at, [](Clock::time_point at, const Mark& other) { return at < other.at; });
        marks_.insert(after, std::move(mark));
        onChanged(*this);
    }

    std::string ProgramUsageModel::summary() const
    {
        const auto lasted = [this](Clock::time_point to) { return durationText(std::chrono::duration_cast<std::chrono::seconds>(to - started_)); };
        switch (state_)
        {
        case State::None:
            return "Start a program with F5 or Ctrl+F5 to see its CPU and memory.";
        case State::Ended:
            if (how_ == How::Debug)
            {
                return (letGo_ ? "detached after " : "ended, debugged for ") + lasted(ended_);
            }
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
        const char* const what = how_ == How::Run ? "running for " : paused() ? "paused, debugged for " : "debugged for ";
        return what + lasted(latest_->at) +
               (children == 0 ? std::string() : ", " + std::to_string(children) + (children == 1 ? " child process" : " child processes"));
    }

    ProgramUsageModel::Clock::time_point ProgramUsageModel::to() const
    {
        const Clock::time_point least = started_ + kShortestRange;
        return latest_ && latest_->at > least ? latest_->at : least;
    }
}
