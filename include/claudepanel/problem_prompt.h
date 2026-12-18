// ProblemPrompt: the prompt "Fix with Claude" sends for build problems (docs/ide-claude-panel-plan.md §3, §6): each
// problem, the compiler's notes on it, where it is and the lines around it. All of it shows in the conversation.
#pragma once

#include <build/diagnostics.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace claudepanel {

class ProblemPrompt {
public:
    static constexpr std::size_t kContextLines = 8;       // above and below, for one problem
    static constexpr std::size_t kContextLinesMany = 3;   // the same, when several are sent
    static constexpr std::size_t kMaxProblems = 10;
    static constexpr std::size_t kMaxNotes = 5;
    static constexpr std::size_t kMaxLineChars = 300;     // bytes; a longer source line is cut

    // A problem and the notes the tool printed after it.
    struct Item {
        build::Diagnostic problem;
        std::vector<build::Diagnostic> notes;
    };
    // A file's text as it is now (UTF-8), or nothing: then only the location is sent.
    using Source = std::function<std::optional<std::string>(const std::filesystem::path& file)>;

    // One item per error or warning, in order: the Problems list's rows. A note before any problem is dropped.
    static std::vector<Item> items(const std::vector<build::Diagnostic>& all);

    static std::string fixOne(const Item& item, const Source& source);
    // The errors among `items`, the first kMaxProblems of them; empty when there are none.
    static std::string fixErrors(const std::vector<Item>& items, const Source& source);
    // One problem as the prompts write it: heading, location, notes, the lines around it.
    static std::string describe(const Item& item, const Source& source, std::size_t context);

private:
    static std::string excerpt(const build::Diagnostic& problem, const Source& source, std::size_t context);
    static std::string heading(const build::Diagnostic& d);
    static std::string location(const build::Diagnostic& d);
};

} // namespace claudepanel
