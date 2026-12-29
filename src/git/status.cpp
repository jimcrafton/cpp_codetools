#include <git/status.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <tuple>

namespace git {

namespace {

FileState stateOf(char letter) {
    switch (letter) {
    case 'A':
        return FileState::Added;
    case 'D':
        return FileState::Deleted;
    case 'R':
    case 'C':
        return FileState::Renamed;
    default:
        return FileState::Modified;
    }
}

// The text up to the next `separator`, and past it.
std::string next(const std::string& text, std::size_t& at, char separator) {
    if (at >= text.size()) {
        return {};   // cut off
    }
    std::size_t end = text.find(separator, at);
    end = end == std::string::npos ? text.size() : end;
    std::string part = text.substr(at, end - at);
    at = end + 1;
    return part;
}

bool startsWith(const std::string& text, const char* start) {
    return text.rfind(start, 0) == 0;
}

bool isObjectId(const std::string& text) {
    return text.size() >= 40 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

}  // namespace

const char* stateName(FileState state) {
    switch (state) {
    case FileState::Modified:
        return "modified";
    case FileState::Added:
        return "added";
    case FileState::Deleted:
        return "deleted";
    case FileState::Renamed:
        return "renamed";
    case FileState::Untracked:
        return "untracked";
    case FileState::Ignored:
        return "ignored";
    case FileState::Conflicted:
        return "conflicted";
    }
    return "";
}

const char* stateLetter(FileState state) {
    switch (state) {
    case FileState::Modified:
        return "M";
    case FileState::Added:
        return "A";
    case FileState::Deleted:
        return "D";
    case FileState::Renamed:
        return "R";
    case FileState::Untracked:
        return "U";
    case FileState::Ignored:
        return "";
    case FileState::Conflicted:
        return "!";
    }
    return "";
}

FileState StatusEntry::state() const {
    if (conflicted) {
        return FileState::Conflicted;
    }
    if (untracked || ignored) {
        return untracked ? FileState::Untracked : FileState::Ignored;
    }
    if (staged == 'R' || staged == 'A') {
        return unstaged == 'D' ? FileState::Deleted : stateOf(staged);
    }
    return stateOf(unstaged != '.' ? unstaged : staged);
}

FileState StatusEntry::stagedState() const {
    return stateOf(staged);
}

FileState StatusEntry::unstagedState() const {
    return conflicted || untracked ? state() : stateOf(unstaged);
}

bool StatusEntry::operator==(const StatusEntry& o) const {
    return std::tie(path, oldPath, staged, unstaged, conflicted, untracked, ignored, submodule) ==
           std::tie(o.path, o.oldPath, o.staged, o.unstaged, o.conflicted, o.untracked, o.ignored, o.submodule);
}

bool Status::operator==(const Status& o) const {
    return std::tie(commit, branch, upstream, counted, ahead, behind, entries) ==
           std::tie(o.commit, o.branch, o.upstream, o.counted, o.ahead, o.behind, o.entries);
}

std::vector<std::string> statusArguments() {
    // Submodules: only whether they are at another commit. Looking into one would use its own config.
    return {"status", "--porcelain=v2", "--branch", "-z", "--untracked-files=all", "--ignored=matching", "--ignore-submodules=dirty"};
}

std::vector<std::string> diffArguments() {
    // diff.submodule=diff would run git in the submodule, and so would looking for changes in one.
    return {"diff", "--no-ext-diff", "--no-textconv", "--submodule=short", "--ignore-submodules=dirty"};
}

bool parseStatus(const std::string& output, Status& status) {
    status = Status();
    for (std::size_t at = 0; at < output.size();) {
        const std::string record = next(output, at, '\0');
        if (record.size() < 3 || record[1] != ' ') {
            return false;
        }
        if (record[0] == '#') {
            std::size_t from = 2;
            const std::string name = next(record, from, ' ');
            const std::string value = from < record.size() ? record.substr(from) : std::string();
            if (name == "branch.oid") {
                status.commit = value == "(initial)" ? std::string() : value;
            } else if (name == "branch.head") {
                status.branch = value == "(detached)" ? std::string() : value;
            } else if (name == "branch.upstream") {
                status.upstream = value;
            } else if (name == "branch.ab") {
                std::size_t part = 0;
                status.ahead = static_cast<std::size_t>(std::strtoull(next(value, part, ' ').c_str() + 1, nullptr, 10));
                status.behind = part < value.size() ? static_cast<std::size_t>(std::strtoull(value.c_str() + part + 1, nullptr, 10)) : 0;
                status.counted = true;
            }
            continue;
        }
        StatusEntry entry;
        if (record[0] == '?' || record[0] == '!') {
            entry.path = record.substr(2);
            (record[0] == '?' ? entry.untracked : entry.ignored) = true;
            status.entries.push_back(std::move(entry));
            continue;
        }
        // How many fields come before the path, which may have spaces.
        const std::size_t fields = record[0] == '1' ? 8 : record[0] == '2' ? 9 : record[0] == 'u' ? 10 : 0;
        if (fields == 0) {
            return false;
        }
        std::size_t from = 0;
        for (std::size_t i = 0; i < fields; ++i) {
            const std::string field = next(record, from, ' ');
            if (i == 1) {
                if (field.size() != 2) {
                    return false;
                }
                entry.staged = field[0];
                entry.unstaged = field[1];
            } else if (i == 2) {
                entry.submodule = !field.empty() && field[0] == 'S';
            }
        }
        if (from >= record.size()) {
            return false;
        }
        entry.path = record.substr(from);
        entry.conflicted = record[0] == 'u';
        if (record[0] == '2') {
            entry.oldPath = next(output, at, '\0');
        }
        status.entries.push_back(std::move(entry));
    }
    return true;
}

std::vector<BlameLine> parseBlame(const std::string& output) {
    std::vector<BlameLine> lines;
    std::map<std::string, BlameLine> commits;   // told about once
    BlameLine now;
    for (std::size_t at = 0; at < output.size();) {
        std::string line = next(output, at, '\n');
        if (!line.empty() && line.back() == '\r' && line[0] != '\t') {
            line.pop_back();
        }
        if (!line.empty() && line[0] == '\t') {   // the line's text ends it
            commits[now.commit] = now;
            lines.push_back(now);
            continue;
        }
        std::size_t from = 0;
        const std::string name = next(line, from, ' ');
        const std::string value = from < line.size() ? line.substr(from) : std::string();
        if (isObjectId(name)) {
            const auto known = commits.find(name);
            now = known != commits.end() ? known->second : BlameLine();
            now.commit = name;
            std::size_t part = 0;
            next(value, part, ' ');
            now.line = part < value.size() ? static_cast<std::size_t>(std::strtoull(value.c_str() + part, nullptr, 10)) : 0;
        } else if (name == "author") {
            now.author = value;
        } else if (name == "author-time") {
            now.time = std::strtoll(value.c_str(), nullptr, 10);
        } else if (name == "summary") {
            now.summary = value;
        }
    }
    return lines;
}

std::vector<std::string> logArguments(std::size_t count) {
    return {"log", "-z", "--no-show-signature", "--no-ext-diff", "--no-textconv", "--no-color", "--format=%H%n%an%n%at%n%s", "-n", std::to_string(count)};
}

std::vector<LogEntry> parseLog(const std::string& output) {
    std::vector<LogEntry> entries;
    for (std::size_t at = 0; at < output.size();) {
        const std::string record = next(output, at, '\0');
        std::size_t from = 0;
        LogEntry entry;
        entry.commit = next(record, from, '\n');
        if (!isObjectId(entry.commit) || from > record.size()) {
            continue;
        }
        entry.author = next(record, from, '\n');
        entry.time = from < record.size() ? std::strtoll(next(record, from, '\n').c_str(), nullptr, 10) : 0;
        entry.subject = from < record.size() ? next(record, from, '\n') : std::string();
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::string relativeDate(std::int64_t time, std::int64_t now) {
    const std::int64_t seconds = now - time;
    const auto some = [](std::int64_t count, const char* unit) {
        return std::to_string(count) + " " + unit + (count == 1 ? " ago" : "s ago");
    };
    constexpr std::int64_t kMinute = 60;
    constexpr std::int64_t kHour = 60 * kMinute;
    constexpr std::int64_t kDay = 24 * kHour;
    if (seconds < kMinute) {
        return "just now";
    }
    if (seconds < kHour) {
        return some(seconds / kMinute, "minute");
    }
    if (seconds < kDay) {
        return some(seconds / kHour, "hour");
    }
    if (seconds < 2 * kDay) {
        return "yesterday";
    }
    if (seconds < 14 * kDay) {
        return some(seconds / kDay, "day");
    }
    if (seconds < 60 * kDay) {
        return some(seconds / (7 * kDay), "week");
    }
    if (seconds < 730 * kDay) {
        return some(seconds / (30 * kDay), "month");
    }
    return some(seconds / (365 * kDay), "year");
}

}  // namespace git
