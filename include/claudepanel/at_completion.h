// @file / @symbol in the Claude panel's input (docs/ide-claude-panel-plan.md §6): where the "@word" being typed is,
// and which files may be offered for it. Only files under the open folder are offered: a path is checked where it
// really leads (links and junctions followed), so nothing outside gets in this way.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace claudepanel {

class AtCompletion {
public:
    static constexpr std::size_t kMaxOffered = 30;

    enum class Want { Any, File, Symbol };
    // The "@word" ending at `caret` in `text`: "@main", "@file:main", "@symbol:Session".
    struct Query {
        std::size_t start = 0;    // the '@'
        std::size_t length = 0;   // to the caret
        Want want = Want::Any;
        std::string word;         // after the '@' and any "file:" / "symbol:" prefix (UTF-8)
    };
    // Nothing when the caret is not at the end of such a word (an '@' starts it at the text's start or after a space).
    static std::optional<Query> at(const std::wstring& text, std::size_t caret);

    struct FileItem {
        std::string path;       // absolute (UTF-8), as given
        std::string relative;   // to the folder, forward slashes
    };
    // The candidates under `folder` whose relative path contains `word` (any case), names that start with it first,
    // at most `limit`. Anything that leads outside the folder, or is not on a local drive, is dropped.
    static std::vector<FileItem> files(const std::string& folder, const std::vector<std::string>& candidates,
                                       const std::string& word, std::size_t limit = kMaxOffered);
};

} // namespace claudepanel
