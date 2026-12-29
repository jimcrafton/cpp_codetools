// What `git status --porcelain=v2 --branch -z`, `git blame --porcelain` and our `git log` format say.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace git {

enum class FileState { Modified, Added, Deleted, Renamed, Untracked, Ignored, Conflicted };
const char* stateName(FileState state);     // "modified"
const char* stateLetter(FileState state);   // "M", as git and other IDEs show it; "" for ignored

struct StatusEntry {
    std::string path;      // from the work tree's top, '/' between
    std::string oldPath;   // of a rename or copy
    char staged = '.';     // git's letters: the staging area against the last commit,
    char unstaged = '.';   // and the file against the staging area
    bool conflicted = false;
    bool untracked = false;
    bool ignored = false;
    bool submodule = false;

    bool isStaged() const { return !conflicted && !untracked && !ignored && staged != '.'; }
    bool isUnstaged() const { return conflicted || untracked || unstaged != '.'; }
    FileState state() const;          // the file's, for a badge
    FileState stagedState() const;    // one side's, for the Changes panel
    FileState unstagedState() const;
    bool operator==(const StatusEntry& other) const;
};

struct Status {
    std::string commit;     // the last one's id; empty before the first
    std::string branch;     // empty: not on one (detached)
    std::string upstream;   // "origin/main"; empty: none
    bool counted = false;   // ahead and behind are known (the upstream is there)
    std::size_t ahead = 0;
    std::size_t behind = 0;
    std::vector<StatusEntry> entries;

    bool operator==(const Status& other) const;
    bool operator!=(const Status& other) const { return !(*this == other); }
};

// The arguments parseStatus() reads the answer of.
std::vector<std::string> statusArguments();
// `git diff` without the programs a repository or a submodule in it may name; options and paths go after it.
std::vector<std::string> diffArguments();
// False for something else.
bool parseStatus(const std::string& output, Status& status);

struct BlameLine {
    std::string commit;
    std::string author;
    std::int64_t time = 0;   // seconds since 1970
    std::string summary;
    std::size_t line = 0;    // 1-based, in the text asked about
};
std::vector<BlameLine> parseBlame(const std::string& output);

struct LogEntry {
    std::string commit;
    std::string author;
    std::int64_t time = 0;
    std::string subject;
};
std::vector<std::string> logArguments(std::size_t count);   // a path goes after "--"
std::vector<LogEntry> parseLog(const std::string& output);

// "just now", "5 minutes ago", "yesterday", "3 months ago".
std::string relativeDate(std::int64_t time, std::int64_t now);

}  // namespace git
