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
    // Records a program's CPU use with Visual Studio's collector and makes a .ctprofile of it. Every step is a child process and takes
    // up to a few seconds, so all of it is on a thread of its own:
    //   collector start, update   the session, and that it ends by itself once this process is gone
    //   (recording)               until finish(), drop() or the limit
    //   collector stop            the raw recording
    //   codetools_profile         convert, then report
    // Start, finish, drop and abandon it from one thread.
    class ProfileRecorder
    {
    public:
        struct Job
        {
            std::filesystem::path collector;   // VSDiagnostics.exe
            std::filesystem::path converter;   // codetools_profile.exe
            unsigned long pid = 0;             // a program that waits to be resumed
            std::filesystem::path file;        // the .ctprofile to make
            std::filesystem::path raw;         // where the raw recording is kept, over the last one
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
            std::vector<std::string> report;   // the top functions, as a table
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
        // This process is closing: ends what is being done, keeps nothing and calls no handler any more. The collector's session ends with
        // this process. Returns when the thread has ended: at once, or within about 2 s while the session is being started.
        void abandon();

    private:
        enum class Wish { None, Finish, Drop };
        using Lines = std::vector<std::string>;

        void ask(Wish wish);
        void run(const Job& job, const Handlers& handlers);
        Result record(const Job& job, const Handlers& handlers, const std::string& session, const std::filesystem::path& work);
        void convert(const Job& job, const std::filesystem::path& recording, Result& result);
        // One child process to its end. `most`: ended after that, 0 for never. Only one without a limit is ended by abandon().
        int step(const std::vector<std::string>& args, Lines& lines, std::chrono::milliseconds most = std::chrono::milliseconds(0));
        bool abandoned();

        std::mutex mutex_;
        std::condition_variable changed_;
        Wish wish_ = Wish::None;
        bool abandoned_ = false;
        bool canEnd_ = false;      // the step that runs may be ended
        build::Process step_;
        std::thread thread_;       // last: uses the rest
    };
}
