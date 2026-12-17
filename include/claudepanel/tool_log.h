// The Claude panel's tool log on disk: one JSON line per tool call (time, tool, arguments, outcome, how long, why it was
// allowed or denied), a file a day, kept kKeepDays. Long argument strings (file bodies) are kept as length + hash only.
#pragma once

#include <chrono>
#include <filesystem>
#include <string>

namespace claudepanel {

class ToolLog {
public:
    using Clock = std::chrono::system_clock;
    static constexpr int kKeepDays = 30;
    static constexpr std::size_t kMaxArgChars = 200;   // longer strings become "<N chars, fnv1a XXXXXXXXXXXXXXXX>"
    static constexpr const char* kFilePrefix = "tools-";
    static constexpr const char* kFileSuffix = ".jsonl";

    struct Record {
        Clock::time_point time;
        std::string conversation;
        std::string tool;
        std::string argsJson;   // a JSON object
        std::string outcome;    // ok, failed, denied, unfinished
        std::string policy;     // "user: allow once", "rule: allowed without asking", ...
        double seconds = -1.0;  // negative: not known
    };

    explicit ToolLog(std::filesystem::path folder) : folder_(std::move(folder)) {}
    const std::filesystem::path& folder() const { return folder_; }

    // Appends to the day's file (the folder made when missing). False when it cannot be written.
    bool append(const Record& record) const;
    // Removes the log files older than kKeepDays before `now`; returns how many.
    int prune(Clock::time_point now) const;

    std::filesystem::path fileFor(Clock::time_point time) const;   // local date
    static std::string line(const Record& record);                 // no newline; tokens redacted
    static std::string shortenedArgs(const std::string& argsJson);
    static std::string quoted(const std::string& text);             // a JSON string literal

private:
    std::filesystem::path folder_;
};

}  // namespace claudepanel
