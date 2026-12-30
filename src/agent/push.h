// Makes a work folder what codetools wants it to be, touching only what codetools put there itself.
#pragma once

#include "jobs.h"

#include <remote/work.h>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace agent {

// A folder's files, reached one name at a time and never through a link.
class Folder {
public:
    Folder() = default;
    ~Folder();
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    // `relative` in `base` (which may be reached through links), made when missing. False: errno says why.
    bool open(const std::string& base, const std::string& relative);
    int descriptor() const { return folder_; }
    // The folder that `path` is in, as a descriptor the caller closes; `name`: the last part. -1: errno.
    int parentOf(const std::string& path, std::string& name, bool make) const;
    // Removes a file, and the folders that are empty without it.
    bool remove(const std::string& path) const;

private:
    int folder_ = -1;
};

// "push" {work, area}. In: "data", the list of remote::Wanted, then "listed". Out: "data" {what: "send" | "conflict" | "delete"}, paths with a NUL
// after each, then "plan" {send, conflicts, remove}. With a conflict (a file that isn't as we left it) nothing is changed, and it ends. Else in:
// "data", the files to send one after the other in that order. "end" {sent, removed} or {error}.
class PushJob : public Job {
public:
    static constexpr std::size_t kMaxList = 64u << 20;

    PushJob(remote::Link& link, const remote::Message& request);
    ~PushJob() override;

    bool message(remote::Message& message) override;
    void kill() override;

private:
    // What we left there.
    struct Record {
        bool executable = false;
        std::string sum;
        std::size_t size = 0;
        long long modified = 0;   // nanoseconds: with the size, whether it must be read again
    };
    enum class Is { Missing, Same, Other };   // Same: as `sum`

    void run();
    bool prepare(std::string& error);
    bool readRecords();
    bool record(const std::string& path, const Record* now);   // null: it is gone
    Is look(const std::string& path, const std::string& sum, const Record* known, Record& now) const;
    bool plan(const std::string& list, std::string& error);
    bool write(const remote::Wanted& file, std::string& error);
    // Up to `size` bytes of input; empty: killed.
    std::string take(std::size_t size);
    bool takeList(std::string& list);
    void tell(const char* what, const std::vector<std::string>& paths);

    std::string work_;
    std::string area_;
    Folder home_;     // ~/.codetools/work/<work>
    Folder files_;    // its area
    int records_ = -1;
    int lock_ = -1;
    std::map<std::string, Record> known_;
    std::vector<remote::Wanted> send_;
    std::vector<std::string> remove_;
    std::vector<std::string> conflicts_;

    std::mutex mutex_;
    std::condition_variable changed_;
    std::string input_;
    bool listed_ = false;
    bool killed_ = false;
    std::thread worker_;
};

} // namespace agent
