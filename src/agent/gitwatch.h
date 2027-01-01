// What changes in a repository's own folder (RH-6e): a commit, a branch, the staging area, by whoever it is.
#pragma once

#include "jobs.h"

#include <atomic>
#include <chrono>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace agent {

// Says that something did, not what: git is asked then. Where the system can't tell, it looks every few seconds.
class GitWatcher {
public:
    static constexpr std::chrono::milliseconds kQuiet{100};
    static constexpr std::chrono::milliseconds kLongest{1000};
    static constexpr std::chrono::milliseconds kPoll{3000};
    static constexpr std::size_t kMaxFolders = 5000;   // of branches and tags

    // folders: .git, and the one a worktree shares with others.
    explicit GitWatcher(std::set<std::string> folders, bool polling = false);
    ~GitWatcher();
    GitWatcher(const GitWatcher&) = delete;
    GitWatcher& operator=(const GitWatcher&) = delete;

    bool start(std::string& error);
    bool next();   // waits for a change. False: stopped
    void stop();   // from any thread

private:
    std::string look();   // what there is, as one text; follows the folders when the system tells
    bool wait(std::chrono::milliseconds time);

    const std::set<std::string> folders_;
    bool polling_ = false;
    std::atomic<bool> stopped_{false};
    int wake_[2] = {-1, -1};
    int events_ = -1;
    std::string last_;
};

// "gitwatch" {folders:[...]}: "watching" {}, then "changed" {} each time. Until "kill"; "end" {error}.
class GitWatchJob : public Job {
public:
    GitWatchJob(remote::Link& link, const remote::Message& request);
    ~GitWatchJob() override;

    bool message(remote::Message& message) override;
    void kill() override { watcher_.stop(); }

private:
    void run();

    GitWatcher watcher_;
    std::thread worker_;
};

} // namespace agent
