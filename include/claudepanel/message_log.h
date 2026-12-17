// The Claude message log (docs/ide-claude-panel-plan.md §3): every line between the IDE and the sidecar, every SDK
// message the sidecar saw, the sidecar's stderr, and the IDE tools the panel's agent called. Bounded; no I/O.
#pragma once

#include <claudepanel/sidecar_host.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace claudepanel {

class MessageLog {
public:
    using Clock = std::chrono::system_clock;

    enum class Source { ToSidecar, FromSidecar, Stream, Sdk, Stderr, Mcp, Host };
    static constexpr std::size_t kSourceCount = 7;
    static constexpr std::size_t kMaxEntries = 5000;          // the oldest go first
    static constexpr std::size_t kMaxDetailBytes = 64 * 1024; // per entry, the rest cut with a note
    static constexpr std::size_t kMaxSummaryChars = 200;
    static constexpr const char* kTokenMarker = "sk-ant-";   // Anthropic login tokens and API keys start so

    struct Entry {
        std::uint64_t number = 0;   // from 1, not reused after clear()
        Clock::time_point time;
        Source source = Source::FromSidecar;
        std::string kind;
        std::string summary;        // one line
        std::string detail;         // the whole message, indented JSON (or the line as it came)
    };

    struct Filter {
        std::array<bool, kSourceCount> shown{true, true, false, true, true, true, true};   // streaming hidden
        std::string text;           // case-blind, in kind, summary or detail
        bool matches(const Entry& entry) const;
    };

    void onEvent(const SidecarEvent& event, Clock::time_point now);
    // A codetools tool the panel's agent called: its arguments and the IDE's answer (JSON text).
    void addMcpCall(const std::string& tool, const std::string& argsJson, const std::string& replyJson, bool failed,
                    Clock::time_point now);
    void clear();

    const std::deque<Entry>& entries() const { return entries_; }
    std::uint64_t dropped() const { return dropped_; }   // let go past kMaxEntries since the last clear()
    std::vector<const Entry*> filtered(const Filter& filter) const;
    // The entry numbered `number`, or null when it was let go (numbers are consecutive).
    const Entry* find(std::uint64_t number) const;

    static const char* sourceName(Source source);
    static std::string timeText(Clock::time_point time);   // local HH:MM:SS.mmm
    // Login tokens and API keys ("sk-ant-...") replaced, should one ever reach a message.
    static std::string redacted(std::string text);

private:
    void add(Source source, std::string kind, std::string summary, std::string detail, Clock::time_point now);

    std::deque<Entry> entries_;
    std::uint64_t next_ = 1;
    std::uint64_t dropped_ = 0;
};

} // namespace claudepanel
