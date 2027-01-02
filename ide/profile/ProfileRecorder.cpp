#include "ProfileRecorder.h"

#include "ProfileSource.h"
#include "ProfileStore.h"

#include <git/history.h>
#include <profile/profile.h>

#include <exception>
#include <stdexcept>
#include <utility>

namespace codetools
{
    namespace
    {
        constexpr std::chrono::seconds kStartTime{ 20 };   // it takes a fraction of a second
        constexpr std::chrono::seconds kEndTime{ 10 };     // the same, when nothing is to be kept

        // What the collector said first.
        std::string said(const std::vector<std::string>& lines)
        {
            return lines.empty() ? "it said nothing" : lines.front();
        }
    }

    ProfileRecorder::~ProfileRecorder()
    {
        abandon();
    }

    void ProfileRecorder::start(Job job, Handlers handlers)
    {
        if (thread_.joinable())
        {
            thread_.join();   // done has been said
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (abandoned_)
            {
                throw std::runtime_error("ProfileRecorder::start: abandoned");
            }
            wish_ = Wish::None;
        }
        thread_ = std::thread([this, job = std::move(job), handlers = std::move(handlers)]() { run(job, handlers); });
    }

    void ProfileRecorder::ask(Wish wish)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            wish_ = wish;
        }
        changed_.notify_all();
    }

    void ProfileRecorder::abandon()
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            abandoned_ = true;
        }
        changed_.notify_all();
        if (thread_.joinable())
        {
            thread_.join();
        }
    }

    void ProfileRecorder::run(const Job& job, const Handlers& handlers)
    {
        Result result;
        try
        {
            result = record(job, handlers);
        }
        catch (const std::exception& e)
        {
            result.error = e.what();
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (abandoned_)
            {
                return;
            }
        }
        handlers.done(result);
    }

    ProfileRecorder::Result ProfileRecorder::record(const Job& job, const Handlers& handlers)
    {
        Result result;
        std::filesystem::create_directories(job.file.parent_path());
        build::ProcessOptions options;
        options.lowPriority = false;
        options.fullSpeed = true;
        options.input = true;
        options.endsItself = true;
        options.args = { job.collector.u8string(), "sample", "--controlled", "--pid", std::to_string(job.pid), "--rate", std::to_string(job.rate),
                         "--symbols", job.symbols.u8string(), "--out", job.file.u8string() };
        const auto add = [&options](const char* name, const std::string& value) {
            if (!value.empty())
            {
                options.args.push_back(name);
                options.args.push_back(value);
            }
        };
        add("--preset", job.preset);
        add("--note", job.note);
        const std::string commit = job.git ? git::headOf(*job.git) : std::string();
        add("--commit", commit);

        std::unique_lock<std::mutex> lock(mutex_);
        recording_ = stopping_ = ended_ = false;
        lines_.clear();
        if (wish_ != Wish::None || abandoned_)
        {
            return result;
        }
        lock.unlock();
        std::string error;
        const bool started = collector_.start(options, [this](const std::string& line) {
            const std::lock_guard<std::mutex> saying(mutex_);
            if (line == "recording")
            {
                recording_ = true;
            }
            else if (line == "stopping")
            {
                stopping_ = true;
            }
            else
            {
                lines_.push_back(line);
            }
            changed_.notify_all();
        }, [this](int exitCode) {
            const std::lock_guard<std::mutex> ending(mutex_);
            code_ = exitCode;
            ended_ = true;
            changed_.notify_all();
        }, error);
        if (!started)
        {
            result.error = "the recorder did not start: " + error;
            return result;
        }
        lock.lock();
        // Keeps nothing. Ended by force only when it hangs: it may be holding a thread of the program.
        const auto leave = [&]() {
            lock.unlock();
            collector_.closeInput();
            lock.lock();
            const bool hangs = !changed_.wait_for(lock, kEndTime, [this]() { return ended_; });
            lock.unlock();
            if (hangs)
            {
                collector_.kill();
            }
            collector_.wait();
        };
        const bool answered = changed_.wait_for(lock, kStartTime, [this]() { return recording_ || ended_ || wish_ != Wish::None || abandoned_; });
        if (ended_ && !recording_)
        {
            result.error = "the recorder did not start: " + said(lines_);
            lock.unlock();
            collector_.wait();
            return result;
        }
        if (!answered)
        {
            leave();
            result.error = "the recorder did not start: it does not answer";
            return result;
        }
        bool limit = false;
        if (wish_ == Wish::None && !abandoned_)
        {
            lock.unlock();
            handlers.recording();
            lock.lock();
            limit = !changed_.wait_for(lock, job.limit, [this]() { return stopping_ || ended_ || wish_ != Wish::None || abandoned_; });
        }
        if (wish_ == Wish::Drop || abandoned_)
        {
            leave();
            return result;
        }
        lock.unlock();
        handlers.stopping(limit);
        collector_.write("stop\n");   // it may have stopped by itself: the program has ended
        lock.lock();
        changed_.wait(lock, [this]() { return ended_ || wish_ == Wish::Drop || abandoned_; });
        if (!ended_)
        {
            leave();
            return result;
        }
        const int code = code_;
        std::vector<std::string> lines = std::move(lines_);
        lock.unlock();
        collector_.wait();
        if (code != 0)
        {
            result.error = "no profile was made: " + said(lines);
            return result;
        }
        result.file = job.file;
        result.notes = std::move(lines);
        try
        {
            keepSources(profile::loadProfile(job.file), { ProfileStore::sourcesOf(job.file), job.git, commit });
        }
        catch (const std::exception&)
        {
            // Nothing is lost but where lines are after an edit; a file that can't be read says so when it is opened.
        }
        return result;
    }
}
