// The jobs for the user's own folders on the host (RH-6).
#pragma once

#include "files.h"
#include "jobs.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace agent {

// Why the user's folder can't be worked in, for the user; empty: it can. real: where the path leads.
std::string openProblem(const std::string& path, std::string& real);

// "folder" {path}: a folder the user opened, until "kill". "opened" {}, or "end" {error, real}; real: where a path with links in it leads.
// Then one request after the other, each with its answer "result" {ok} or {error}:
//   "list" {}                               "data", remote::Listed after remote::Listed, then "result" {git, note}
//   "read" {size, limit}, "data"            paths with a NUL after each, `size` bytes in all. "data": for each a remote::Fetched and its bytes
//   "ignored" {size}, "data"                paths as for "read". "data": those git ignores there, then "result" {git}: false when it can't say
//   "write" {path, old, size, executable}, "data"     old, and what follows: ProjectFolder
//   "delete" {path, old}, "rename" {path, to, old}, "remove-folder" {path}
// "result" of the last four: {sum, stamp} too, and {conflict, other} when the host's file isn't as expected: then nothing was changed.
class FolderJob : public Job {
public:
    static constexpr std::size_t kMaxNames = 64u << 20;

    FolderJob(remote::Link& link, const remote::Message& request, const build::Environment& env);
    ~FolderJob() override;

    bool message(remote::Message& message) override;
    void kill() override;

private:
    struct Request {
        std::string type;
        std::string path;
        std::string to;
        std::string old;
        std::size_t size = 0;
        std::size_t limit = 0;
        bool executable = false;
        std::string data;
    };

    void run();
    bool next(Request& request);                       // false: killed
    bool take(std::size_t size, std::string& bytes);   // the data after a request
    bool serve(const Request& request);                // false: the other side makes no sense, or is gone
    bool list();
    bool read(const std::string& names, std::size_t limit);
    bool ignored(const std::string& names);
    void answer(const Change& change);

    const std::string path_;
    const build::Environment env_;
    const ProjectFolder folder_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Request> requests_;
    std::atomic<bool> killed_{false};
    std::thread worker_;
};

// "browse" {path}: the folders in one, for the user to pick from; links are followed. Empty: the home folder. "data", names with a NUL after each,
// then "end" {path, refusal, more} or {error}. refusal: why this one can't be opened as a project. more: not all of them.
class BrowseJob : public Job {
public:
    static constexpr std::size_t kMaxNames = 20000;

    BrowseJob(remote::Link& link, const remote::Message& request);
    ~BrowseJob() override;

    bool message(remote::Message& message) override;
    void kill() override { killed_ = true; }

private:
    void run();

    const std::string path_;
    std::atomic<bool> killed_{false};
    std::thread worker_;
};

} // namespace agent
