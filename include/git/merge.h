// Three versions of a file in a merge, line by line: what each side changed, what git took by itself, and where both changed the same.
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace git {

using Lines = std::vector<std::wstring>;   // without their ends

struct LineSpan {
    std::size_t first = 0;   // 0-based
    std::size_t count = 0;
    std::size_t end() const { return first + count; }
    bool operator==(const LineSpan& other) const { return first == other.first && count == other.count; }
};

enum class MergeSide { Mine, Theirs, Base };

// Parts follow each other without gaps in all three versions.
struct MergePart {
    enum class Kind {
        Same,
        Mine,      // only mine changed it
        Theirs,
        Both,      // both made the same change
        Conflict
    };
    Kind kind = Kind::Same;
    LineSpan mine;
    LineSpan base;
    LineSpan theirs;

    const LineSpan& span(MergeSide side) const { return side == MergeSide::Mine ? mine : side == MergeSide::Theirs ? theirs : base; }
};

// A line of one side.
struct MergePick {
    MergeSide side = MergeSide::Mine;
    std::size_t line = 0;   // in the part
    bool operator==(const MergePick& other) const { return side == other.side && line == other.line; }
};

// What stands for a part in the result.
struct PartResult {
    Lines lines;
    bool settled = true;             // a conflict's: something was decided
    bool taken = true;               // a one-sided change is in
    bool edited = false;             // the lines aren't what the picks or `taken` say
    std::vector<MergePick> picks;    // a conflict's, in the order of the result
};

struct Merge {
    Lines mine;
    Lines base;
    Lines theirs;
    std::vector<MergePart> parts;
    std::vector<PartResult> results;   // one each
    bool endsWithBreak = true;         // the file's last line does

    const Lines& side(MergeSide which) const { return which == MergeSide::Mine ? mine : which == MergeSide::Theirs ? theirs : base; }
    Lines linesOf(std::size_t part, MergeSide which) const;
    // Without a conflict's: what the merge has there before anybody decides.
    Lines byItself(std::size_t part) const;
    Lines picked(std::size_t part, const std::vector<MergePick>& picks) const;
};

Lines splitLines(const std::wstring& text);

std::vector<MergePart> mergeParts(const Lines& mine, const Lines& base, const Lines& theirs);

// `current`: the file as it is, with git's markers or some of them settled. All of its lines are in the results.
Merge readMerge(const std::wstring& mine, const std::wstring& base, const std::wstring& theirs, const std::wstring& current);

// `lines` hold a conflict's markers.
bool hasMarkers(const Lines& lines);

// A conflict with its marker lines.
std::wstring markedText(const Merge& merge, std::size_t part, const std::wstring& mineLabel, const std::wstring& theirsLabel);

// As a file, "\n" between lines: a conflict nobody settled has its markers, with these labels.
std::wstring mergedText(const Merge& merge, const std::vector<PartResult>& results, const std::wstring& mineLabel, const std::wstring& theirsLabel);

// The three versions merged as git would leave the file: a conflict has its markers.
std::wstring mergedText(const std::wstring& mine, const std::wstring& base, const std::wstring& theirs, const std::wstring& mineLabel, const std::wstring& theirsLabel);

// Adds a line where it belongs: lines of a side stay in their order.
void addPick(std::vector<MergePick>& picks, MergePick pick);
// All lines of that side are in.
bool allPicked(const MergePart& part, const std::vector<MergePick>& picks, MergeSide side);
// Lines of one side are in that became what lines of the other are, which are in too.
bool pickedTwice(const Merge& merge, std::size_t part, const std::vector<MergePick>& picks);

// One version as a pane shows it: rows for the head of each conflict, and empty ones where another version has more.
struct MergePane {
    enum class RowKind { Line, Head, Gone, Filler };   // Gone: this side took the lines out here
    struct Row {
        RowKind kind = RowKind::Line;
        std::size_t part = 0;
        std::size_t line = 0;     // in the part
        std::size_t number = 0;   // 1-based, in the file; 0: not a line of it
        std::size_t offset = 0;   // in text
    };
    std::wstring text;
    std::vector<Row> rows;                                    // a line of text each
    std::vector<std::size_t> firstRow;                        // of each part
    std::vector<std::pair<std::size_t, std::size_t>> words;   // what the side changed inside its lines: offset, length
};
// `withBase`: the version before both is shown beside them.
MergePane paneOf(const Merge& merge, MergeSide side, bool withBase);

}  // namespace git
