#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cpptools {

// The files libclang crashed on (docs/ide-plan.md "libclang quarantine"). It recovers from a crash in a parse, a reparse or
// a completion (CXError_Crashed), but the same text would crash it again on every pass. So a text it crashed on isn't parsed
// again with the same flags, by anyone in the process, until release(). Any thread.
class Quarantine {
public:
    static constexpr std::size_t kMaxTextsPerFile = 8;   // the oldest is forgotten past this

    struct Stopped {
        std::string path;   // as it was given
        std::string call;   // "parse", "reparse", "completion", "index", ...
    };

    static Quarantine& instance();

    // Whether libclang crashed on this text of the file with these flags. A hit makes the file stopped() again, unless
    // `shown` is false (the file on disk was asked about, and an editor may hold another text).
    bool holds(const std::string& path, const std::string& content, const std::vector<std::string>& args, bool shown = true);
    // Whether it crashed on any text of the file: a cheap question before reading or hashing one.
    bool knows(const std::string& path) const;
    void add(const std::string& call, const std::string& path, const std::string& content, const std::vector<std::string>& args);
    // The file parsed with another text or flags: it isn't stopped() any more. The text that crashed stays held.
    void parsed(const std::string& path);
    // Forgets the file: its text may be parsed again as it is ("Try again").
    void release(const std::string& path);

    // The files whose last attempt was a crash or was refused.
    std::vector<Stopped> stopped() const;
    bool isStopped(const std::string& path) const;
    // Counts the changes to stopped(), and the texts added.
    std::uint64_t revision() const;

    // Tests: asked before each libclang call; true makes the call report a crash instead of being made.
    using Fault = std::function<bool(const std::string& call, const std::string& path, const std::string& content)>;
    void setTestFault(Fault fault);
    bool testFault(const std::string& call, const std::string& path, const std::string& content) const;

private:
    struct Text {
        std::uint64_t content = 0;
        std::uint64_t flags = 0;
    };
    struct File {
        Stopped shown;
        bool stopped = false;
        std::vector<Text> texts;
    };

    mutable std::mutex mutex_;
    std::map<std::string, File> files_;
    std::uint64_t revision_ = 0;
    Fault fault_;
};

} // namespace cpptools
