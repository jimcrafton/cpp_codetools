#pragma once

#include <build/process.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace git
{
    class Client;
}

namespace codetools
{
    // Records a program's CPU use and makes a .ctprofile of it: codetools_collector does both, as a child process that a thread of this
    // one waits for. The collector stops the program's threads for moments, so it is asked to end, not ended: its input says "stop" or
    // "drop", and it keeps nothing and leaves when the input ends, also when this process is gone.
    // Start, finish, drop and abandon it from one thread.
    class ProfileRecorder
    {
    public:
        struct Job
        {
            std::filesystem::path collector;   // codetools_collector.exe
            unsigned long pid = 0;             // a program that waits to be resumed
            std::filesystem::path file;        // the .ctprofile to make
            unsigned rate = 1000;              // samples for each second of a thread's CPU time
            std::filesystem::path symbols;     // the folder to look for PDBs in first
            std::string preset;                // kept in the file
            std::string note;                  // the same: what to know when reading it
            std::shared_ptr<git::Client> git;  // tells the commit; null: not known
            std::chrono::milliseconds limit{ 0 };
        };
        struct Result
        {
            std::string error;                 // empty: it worked, or it was dropped
            std::filesystem::path file;        // empty: none was made
            std::vector<std::string> notes;    // about PDBs
        };
        // All on the recorder's thread. `done` comes last, once, unless abandon() was called.
        struct Handlers
        {
            std::function<void()> recording;             // the program can run now
            std::function<void(bool limit)> stopping;    // no longer recording; limit: it was time
            std::function<void(const Result&)> done;
        };

        ProfileRecorder() = default;
        ~ProfileRecorder();
        ProfileRecorder(const ProfileRecorder&) = delete;
        ProfileRecorder& operator=(const ProfileRecorder&) = delete;

        // The last one must be done.
        void start(Job job, Handlers handlers);
        // Stops recording and makes the file.
        void finish() { ask(Wish::Finish); }
        // Stops recording and keeps nothing.
        void drop() { ask(Wish::Drop); }
        // This process is closing: ends what is being done, keeps nothing and calls no handler any more. Returns when the collector has
        // ended: at once, unless it hangs.
        void abandon();

    private:
        enum class Wish { None, Finish, Drop };

        void ask(Wish wish);
        void run(const Job& job, const Handlers& handlers);
        Result record(const Job& job, const Handlers& handlers);

        std::mutex mutex_;
        std::condition_variable changed_;
        Wish wish_ = Wish::None;
        bool abandoned_ = false;
        bool recording_ = false;   // what the collector said
        bool stopping_ = false;
        bool ended_ = false;
        int code_ = 0;
        std::vector<std::string> lines_;   // the rest of it
        build::Process collector_;
        std::thread thread_;       // last: uses the rest
    };
}
