// The conflicts git left in a file, as its marker lines say, and what a merge that stopped is between.
#pragma once

#include <git/changes.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace git {

class Client;

enum class Keep { Mine, Theirs, Both };

struct Conflict {
    struct Part {
        std::size_t offset = 0;   // in the text
        std::size_t length = 0;   // with the last line's end
        std::size_t line = 0;     // 0-based
        std::size_t lines = 0;
    };
    std::size_t offset = 0;      // the whole of it, markers and all
    std::size_t length = 0;
    std::size_t firstLine = 0;   // the <<<<<<< line, 0-based
    std::size_t lastLine = 0;    // the >>>>>>> line
    Part mine;
    Part theirs;
    Part base;                   // before both changes; only there when git writes it (merge.conflictStyle)
    bool hasBase = false;
    std::wstring mineLabel;      // what git wrote on the marker lines
    std::wstring theirsLabel;
    // The text has another line like the ======= one in there: where one side ends isn't known.
    bool unclear = false;

    // Filled by compareSides().
    std::vector<std::pair<std::size_t, std::size_t>> words;   // what differs between similar lines: offset, length
    bool alike = false;   // lines of one side are much like the other's: keeping both has them twice
};

std::vector<Conflict> findConflicts(const std::wstring& text);
bool hasConflicts(const std::string& bytes);
void compareSides(const std::wstring& text, Conflict& conflict);
// `conflict` is `text`'s, and not unclear.
Replacement keep(const std::wstring& text, const Conflict& conflict, Keep what);

// What git is in the middle of.
struct MergeState {
    enum class Kind { None, Merge, Rebase, CherryPick, Revert };
    Kind kind = Kind::None;
    // The two sides, for the user; empty: not known (the marker lines have something). In a rebase the first is what the commits
    // are put on, and the second the user's own branch.
    std::string mine;
    std::string mineSubject;     // of its last commit
    std::string theirs;
    std::string theirsSubject;
    std::string message;         // what the commit will say, without git's comments

    bool operator==(const MergeState& other) const {
        return kind == other.kind && mine == other.mine && mineSubject == other.mineSubject && theirs == other.theirs &&
               theirsSubject == other.theirsSubject && message == other.message;
    }
    bool operator!=(const MergeState& other) const { return !(*this == other); }
};
// `branch`: the one checked out; empty: none.
MergeState readMergeState(Client& client, const std::string& branch);

}  // namespace git
