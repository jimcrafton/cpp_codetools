// Which files under a folder change while a command runs (terminal_run). Windows tells (ReadDirectoryChangesExW); only when it
// had to drop some is the folder walked, once, for what was written since. Not `git status`: a repository's own settings can
// make that start a program. It can't tell who wrote a file.
#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace codetools
{
    struct FolderChanges
    {
        struct File
        {
            std::filesystem::path path;
            bool deleted = false;
        };

        std::vector<File> files;   // by path
        bool incomplete = false;   // some were dropped: deleted files may be missing
    };

    class FolderWatch
    {
    public:
        using Handler = std::function<void(FolderChanges)>;   // the watch's thread

        FolderWatch() = default;
        ~FolderWatch();   // stop()
        FolderWatch(const FolderWatch&) = delete;
        FolderWatch& operator=(const FolderWatch&) = delete;

        // Changes count from when this returns. Files under .git, under a folder of `skipped` or under a CMake build folder
        // (one with a CMakeCache.txt) are left out.
        void start(const std::filesystem::path& folder, std::vector<std::filesystem::path> skipped);
        // Ends the watch; `done` gets what changed.
        void finish(Handler done);
        // Ends it with no answer, also one that is on its way. Not from the handler.
        void stop();

    private:
        static constexpr unsigned long kBufferBytes = 64u << 10;
        static constexpr unsigned long kSettleMs = 50;            // after finish(): what Windows has not told yet
        static constexpr unsigned long kMaxSettleMs = 1000;       // however much still changes
        static constexpr std::size_t kMaxPaths = 50000;           // more, and the folder is walked instead

        struct HandleCloser
        {
            void operator()(void* handle) const;
        };
        using Handle = std::unique_ptr<void, HandleCloser>;
        struct Seen
        {
            std::filesystem::path path;
            bool createdHere = false;   // it was not there before
        };

        void run(const std::function<void()>& ready);
        void take(const unsigned char* buffer);
        void walk(const std::filesystem::path& folder);
        bool skips(const std::filesystem::path& path);
        FolderChanges changes();

        std::filesystem::path folder_;
        std::vector<std::filesystem::path> skipped_;
        unsigned long long started_ = 0;            // a FILETIME
        std::map<std::wstring, Seen> seen_;         // by lower-case path; the watch's thread
        std::map<std::wstring, bool> buildFolders_; // folders asked about; the watch's thread
        bool dropped_ = false;                      // the watch's thread
        std::atomic<bool> stopped_{false};
        std::mutex mutex_;                          // done_
        Handler done_;
        Handle end_;                                // an event: finish() or stop()
        std::thread thread_;
    };
}
