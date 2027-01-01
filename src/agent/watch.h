// What changes in the user's folder on the host (RH-6c).
#pragma once

#include "files.h"
#include "jobs.h"

#include <atomic>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace agent {

// On a drive that other computers change too: the system tells only of what is done through this one.
bool isShared(const std::string& path);

// Says which files of a folder changed. The system only tells that something did, in the folders that have files of the project; what it was is
// found by listing them again, so git's rules hold and nothing depends on the order of events. Where the system can't tell (no watches left, a
// network drive, a Mac) the list is made every few seconds.
class FolderWatcher {
public:
    static constexpr std::chrono::milliseconds kQuiet{150};    // after the last event
    static constexpr std::chrono::milliseconds kLongest{1000}; // or this long after the first
    static constexpr std::chrono::milliseconds kPoll{3000};
    static constexpr int kPause = 10;                          // times as long as listing took: a build that writes all the time must not keep us busy
    static constexpr std::size_t kMaxFolders = 100000;

    // polling: not to ask the system at all.
    FolderWatcher(std::string path, build::Environment env, bool polling = false);
    ~FolderWatcher();
    FolderWatcher(const FolderWatcher&) = delete;
    FolderWatcher& operator=(const FolderWatcher&) = delete;

    // From here on nothing is missed. False: error.
    bool start(std::string& error);
    // Waits for changes: each file as it is listed now, or as Kind::Gone when it isn't any more. False: stopped.
    bool next(std::vector<remote::Listed>& changes);
    void stop();   // from any thread

    // Why it lists every few seconds; empty: it doesn't.
    const std::string& polling() const { return polling_; }

private:
    using Files = std::map<std::string, remote::Listed>;

    bool list(Files& files, std::string& error);
    bool look(Files& files, std::string& error);        // lists, and watches the folders in the list
    std::set<std::string> foldersOf(const Files& files);
    std::size_t follow(const std::set<std::string>& folders);   // how many are new
    void poll(const std::string& why);
    bool wait(std::chrono::milliseconds time);           // true: something happened. Ends early when stopped
    bool drain();                                        // the events there are; true: one that matters

    const std::string path_;
    const build::Environment env_;
    const ProjectFolder folder_;
    std::string polling_;
    std::atomic<bool> stopped_{false};
    int wake_[2] = {-1, -1};
    int events_ = -1;
    std::set<int> watches_;
    std::set<std::string> watched_;
    bool foldersChanged_ = true;
    bool git_ = false;
    bool again_ = false;                                 // the last look failed
    std::chrono::milliseconds took_{0};
    Files last_;
};

// "watch" {path}: "watching" {polling}, then for each change "data", remote::Listed after remote::Listed, and "changed". Until "kill"; "end" {error}.
class WatchJob : public Job {
public:
    WatchJob(remote::Link& link, const remote::Message& request, const build::Environment& env);
    ~WatchJob() override;

    bool message(remote::Message& message) override;
    void kill() override { watcher_.stop(); }

private:
    void run();

    const std::string path_;
    FolderWatcher watcher_;
    std::thread worker_;
};

} // namespace agent
