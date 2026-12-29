// Which lines differ between two versions of a file, and the patch that takes one such change over into the other version.
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace git {

// Lines [oldFirst, oldFirst + oldCount) of the old text became [newFirst, newFirst + newCount) of the new one. 0-based; with a
// count of 0, `first` is the line it is before.
struct LineChange {
    std::size_t oldFirst = 0;
    std::size_t oldCount = 0;
    std::size_t newFirst = 0;
    std::size_t newCount = 0;

    bool added() const { return oldCount == 0; }
    bool deleted() const { return newCount == 0; }
    bool operator==(const LineChange& other) const {
        return oldFirst == other.oldFirst && oldCount == other.oldCount && newFirst == other.newFirst && newCount == other.newCount;
    }
};

// By claudepanel::TextDiff: "\r\n" and "\n" lines are the same.
std::vector<LineChange> changesOf(const std::wstring& before, const std::wstring& after);

// The line of the old text that line `line` of the new one is (0-based); false when it is in a change.
bool oldLineOf(const std::vector<LineChange>& changes, std::size_t line, std::size_t& oldLine);

// A stored file's text for comparing: UTF-8 without its byte order mark. False for a binary one (it has a NUL) and for text
// that isn't UTF-8.
bool textOf(const std::string& bytes, std::wstring& text);
// A pointer to a file Git LFS keeps elsewhere, not the file.
bool isLfsPointer(const std::string& bytes);

// The lines with their ends, as they are: "a\r\n", "b\n", "c".
std::vector<std::string> linesWithEnds(const std::string& bytes);
// `text` with the line ends `like` mostly has (LF when it has none).
std::string withLineEndsOf(const std::string& text, const std::string& like);

// A patch for `git apply` that makes one change in a file whose bytes are `before`: `change` is between it and `after`. What comes
// in gets the line ends `before` has, so a work tree's CRLF doesn't get into a repository that keeps LF. To take a staged
// change back: before is the staging area's, after the last commit's, and the change turned around.
std::string patchFor(const std::string& path, const std::string& before, const std::string& after, LineChange change);
LineChange turnedAround(const LineChange& change);
// `before` as that patch leaves it.
std::string withChange(const std::string& before, const std::string& after, const LineChange& change);

// What takes one change back in `after`: `length` characters at `offset` become `text`, the old lines with the line ends `after` has.
struct Replacement {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::wstring text;
};
Replacement takeBack(const std::wstring& before, const std::wstring& after, const LineChange& change);

// In two versions of a line, the parts (offset, length) that aren't in the other: whole words, and of a long name only what differs.
// Empty for both when hardly anything is the same: the whole line changed. What is before the text counts with `indentation`.
struct WordChanges {
    std::vector<std::pair<std::size_t, std::size_t>> before;
    std::vector<std::pair<std::size_t, std::size_t>> after;
};
WordChanges wordChanges(const std::wstring& before, const std::wstring& after, bool indentation = false);

// The same for lines that together became others: for each line, its parts. Where the lines end, and the spaces there, don't count.
struct LinesWordChanges {
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> before;
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> after;
};
LinesWordChanges wordChanges(const std::vector<std::wstring>& before, const std::vector<std::wstring>& after);

}  // namespace git
