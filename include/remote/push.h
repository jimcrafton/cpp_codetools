// Sends a project's files, or a program built here, to a work folder on the host (docs/remote-host-plan.md, RH-2). Blocking: on a worker thread.
#pragma once

#include "remote/agent.h"
#include "remote/work.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace git {
class Client;
}

namespace remote {

struct LocalFile {
    std::string path;              // on the host, relative to the area
    std::filesystem::path file;
    bool executable = false;
};

struct FileList {
    std::vector<LocalFile> files;
    std::vector<std::string> notes;   // for the user: what isn't sent, and what won't work there
};

// Files of the folder that are never sent, whatever git says: ".git" and ".codetools".
// repository: the folder's, or null: a walk that leaves out build folders, what a build makes, and files that look like secrets.
FileList filesOf(const std::filesystem::path& folder, git::Client* repository, const std::atomic<bool>& cancel, std::string& error);

// What the user named: files and folders in `folder`, relative to it. Build output too, but no links.
FileList filesNamed(const std::filesystem::path& folder, const std::vector<std::string>& names, const std::atomic<bool>& cancel, std::string& error);

// Whether a file's time says that it is as it was read, if that was after this call. Windows gives all writes within some 15 ms the same time (2 s on
// FAT), so a file written just now may be written again and not show it.
bool tellsChanges(std::filesystem::file_time_type written);

// The sums of files here, kept while their size and time stay the same. Any thread.
class SumCache {
public:
    // False: it can't be read. script: its first line is a #! that ends with CR LF, which Linux doesn't run.
    bool sum(const std::filesystem::path& file, std::string& sum, std::size_t& size, bool& script);

private:
    struct Entry {
        std::filesystem::file_time_type time;
        std::size_t size = 0;
        std::string sum;
        bool script = false;
    };
    std::mutex mutex_;
    std::map<std::filesystem::path, Entry> entries_;
};

struct PushResult {
    static constexpr std::size_t kMaxNamed = 1000;

    std::string error;                    // empty: done
    std::vector<std::string> conflicts;   // changed on the host since we sent them: nothing was sent or deleted
    std::vector<std::string> sent;
    std::vector<std::string> removed;
    std::vector<std::string> notes;
};

// work, area: remote/work.h. progress: files sent so far, and how many there are.
PushResult push(Agent& agent, const std::string& work, const std::string& area, const std::vector<LocalFile>& files, SumCache& sums, const std::atomic<bool>& cancel,
                const std::function<void(std::size_t done, std::size_t all)>& progress);

} // namespace remote
