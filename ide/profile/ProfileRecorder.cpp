#include "ProfileRecorder.h"

#include "ProfileSource.h"
#include "ProfileStore.h"

#include <git/history.h>
#include <profile/profile.h>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
#include <random>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace codetools
{
    namespace
    {
        constexpr std::chrono::seconds kCollectorTime{ 20 };   // starting a session takes 2 s

        // The collector takes any GUID as the id of a session. A number (0 to 255) would be shared with everything on this computer.
        std::string newSession()
        {
            std::random_device random;
            char text[40];
            std::snprintf(text, sizeof(text), "%08x-%04x-4%03x-a%03x-%08x%04x", random(), random() & 0xFFFFu, random() & 0xFFFu, random() & 0xFFFu, random(),
                          random() & 0xFFFFu);
            return text;
        }

        // The collector exits with 0 whatever happens and its messages are translated, but only an answer about a session it has says "{id}".
        bool hasSession(const std::vector<std::string>& lines, const std::string& session)
        {
            const std::string wanted = "{" + session + "}";
            return std::any_of(lines.begin(), lines.end(), [&](std::string line) {
                std::transform(line.begin(), line.end(), line.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                return line.find(wanted) != std::string::npos;
            });
        }

        // What a tool said first, without the collector's name.
        std::string said(const std::vector<std::string>& lines)
        {
            for (const std::string& line : lines)
            {
                if (line.find_first_not_of(" \t") != std::string::npos && line.rfind("Microsoft (R)", 0) != 0)
                {
                    return line;
                }
            }
            return "it said nothing";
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
            if (canEnd_)
            {
                step_.kill();
            }
        }
        changed_.notify_all();
        if (thread_.joinable())
        {
            thread_.join();
        }
    }

    bool ProfileRecorder::abandoned()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return abandoned_;
    }

    void ProfileRecorder::run(const Job& job, const Handlers& handlers)
    {
        const std::string session = newSession();
        const std::filesystem::path work = job.file.parent_path() / (ProfileStore::kWorkPrefix + session);
        Result result;
        try
        {
            std::filesystem::create_directories(work);
            result = record(job, handlers, session, work);
        }
        catch (const std::exception& e)
        {
            result.error = e.what();
        }
        std::error_code ec;
        std::filesystem::remove_all(work, ec);   // abandoned: the collector still has files in it, and removes them itself
        if (!abandoned())
        {
            handlers.done(result);
        }
    }

    ProfileRecorder::Result ProfileRecorder::record(const Job& job, const Handlers& handlers, const std::string& session, const std::filesystem::path& work)
    {
        const std::string collector = job.collector.u8string();
        const std::filesystem::path recording = work / "recording.diagsession";
        const std::vector<std::string> stop = { collector, "stop", session, "/output:" + recording.u8string() };
        Result result;
        Lines lines;
        Lines ignored;
        step({ collector, "start", session, "/attach:" + std::to_string(job.pid),
               "/loadConfig:" + (job.collector.parent_path() / "AgentConfigs" / "CpuUsageHigh.json").u8string(), "/scratchLocation:" + work.u8string() },
             lines, kCollectorTime);
        if (!hasSession(lines, session))
        {
            step(stop, ignored, kCollectorTime);   // in case there is one after all
            result.error = "Visual Studio's collector did not start: " + said(lines);
            return result;
        }
        lines.clear();
        step({ collector, "update", session, "/lifetimeProcess:" + std::to_string(::GetCurrentProcessId()) }, lines, kCollectorTime);
        const bool endsWithUs = hasSession(lines, session);

        Wish wish = Wish::None;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wish = wish_;
            if (wish == Wish::None && !abandoned_)
            {
                lock.unlock();
                handlers.recording();
                lock.lock();
                changed_.wait_for(lock, job.limit, [this]() { return wish_ != Wish::None || abandoned_; });
                wish = wish_;
            }
            if (abandoned_)
            {
                lock.unlock();
                if (!endsWithUs)
                {
                    step(stop, ignored, kCollectorTime);
                }
                return result;
            }
        }
        handlers.stopping(wish == Wish::None);
        lines.clear();
        step(stop, lines);
        if (abandoned() || wish == Wish::Drop)
        {
            return result;
        }
        std::error_code ec;
        if (!std::filesystem::exists(recording, ec))
        {
            result.error = "Visual Studio's collector gave no recording: " + said(lines);
            return result;
        }
        std::filesystem::rename(recording, job.raw, ec);   // not when the last one is open in another program
        convert(job, ec ? recording : job.raw, result);
        return result;
    }

    void ProfileRecorder::convert(const Job& job, const std::filesystem::path& recording, Result& result)
    {
        const std::string converter = job.converter.u8string();
        std::vector<std::string> args = { converter, "convert", recording.u8string(), "--pid", std::to_string(job.pid), "--symbols", job.symbols.u8string(),
                                          "--out", job.file.u8string() };
        const auto add = [&args](const char* name, const std::string& value) {
            if (!value.empty())
            {
                args.push_back(name);
                args.push_back(value);
            }
        };
        add("--preset", job.preset);
        add("--note", job.note);
        const std::string commit = job.git ? git::headOf(*job.git) : std::string();
        add("--commit", commit);
        Lines lines;
        if (step(args, lines) != 0)
        {
            result.error = "no profile was made: " + said(lines);
            return;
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
    }

    int ProfileRecorder::step(const std::vector<std::string>& args, Lines& lines, std::chrono::milliseconds most)
    {
        build::ProcessOptions options;
        options.args = args;
        options.lowPriority = false;
        bool ended = false;
        int code = -1;
        std::string error;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            canEnd_ = most.count() == 0;
            if (canEnd_ && abandoned_)
            {
                return -1;
            }
            // Started under the lock, so that abandon() either prevents it or ends it.
            if (!step_.start(options, [&lines](const std::string& line) { lines.push_back(line); }, [&](int exitCode) {
                    const std::lock_guard<std::mutex> ending(mutex_);
                    code = exitCode;
                    ended = true;
                    changed_.notify_all();
                }, error))
            {
                lines.push_back(error);
                return -1;
            }
        }
        {
            std::unique_lock<std::mutex> lock(mutex_);
            const auto over = [&ended]() { return ended; };
            if (most.count() == 0)
            {
                changed_.wait(lock, over);
            }
            else if (!changed_.wait_for(lock, most, over))
            {
                step_.kill();
            }
        }
        step_.wait();
        const std::lock_guard<std::mutex> lock(mutex_);
        canEnd_ = false;
        return code;
    }
}
