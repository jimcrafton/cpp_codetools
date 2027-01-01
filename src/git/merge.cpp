#include <git/merge.h>

#include <git/alignment.h>
#include <git/changes.h>
#include <git/conflicts.h>

#include <algorithm>
#include <cwctype>
#include <iterator>
#include <stdexcept>

namespace git {

namespace {

constexpr std::size_t kJoined = 3;             // lines between two conflicts that git makes one
constexpr std::size_t kMostRounds = 50;
constexpr std::size_t kLongestCompared = 2000;   // characters in a line
constexpr std::size_t kTellingCharacters = 4;

using Kind = MergePart::Kind;

std::wstring joined(const Lines& lines) {
    std::wstring text;
    for (const std::wstring& line : lines) {
        text += line;
        text += L'\n';
    }
    return text;
}

Lines cut(const Lines& lines, std::size_t from, std::size_t to) {
    return Lines(lines.begin() + static_cast<std::ptrdiff_t>(from), lines.begin() + static_cast<std::ptrdiff_t>(to));
}

void append(Lines& to, const Lines& lines) {
    to.insert(to.end(), lines.begin(), lines.end());
}

bool equal(const Lines& a, const LineSpan& inA, const Lines& b, const LineSpan& inB) {
    return inA.count == inB.count && std::equal(a.begin() + static_cast<std::ptrdiff_t>(inA.first), a.begin() + static_cast<std::ptrdiff_t>(inA.end()),
                                                b.begin() + static_cast<std::ptrdiff_t>(inB.first));
}

bool isTelling(const std::wstring& line) {
    return static_cast<std::size_t>(std::count_if(line.begin(), line.end(), [](wchar_t c) { return std::iswalnum(c) != 0; })) > kTellingCharacters;
}

// Takes parts one after the other and leaves out empty ones.
class Parts {
public:
    void add(Kind kind, std::size_t mine, std::size_t base, std::size_t theirs) {
        if (mine + base + theirs > 0) {
            const MergePart before = all.empty() ? MergePart() : all.back();
            all.push_back({kind, {before.mine.end(), mine}, {before.base.end(), base}, {before.theirs.end(), theirs}});
        }
    }
    std::vector<MergePart> all;
};

// A conflict without what both sides have at its start and end.
void addConflict(Parts& parts, const Lines& mine, const Lines& theirs, const MergePart& part) {
    std::size_t start = 0;
    const std::size_t most = part.mine.count < part.theirs.count ? part.mine.count : part.theirs.count;
    while (start < most && mine[part.mine.first + start] == theirs[part.theirs.first + start]) {
        ++start;
    }
    std::size_t end = 0;
    while (end < most - start && mine[part.mine.end() - 1 - end] == theirs[part.theirs.end() - 1 - end]) {
        ++end;
    }
    parts.add(Kind::Both, start, 0, start);
    const std::size_t mineCount = part.mine.count - start - end;
    const std::size_t theirCount = part.theirs.count - start - end;
    if (part.base.count > 0) {
        parts.add(Kind::Conflict, mineCount, part.base.count, theirCount);
    } else {
        // Both added lines: those they have in common aren't in conflict.
        const std::size_t mineFirst = part.mine.first + start;
        const std::size_t theirFirst = part.theirs.first + start;
        std::size_t mineAt = 0;
        std::size_t theirAt = 0;
        for (const LineChange& change : changesOf(joined(cut(mine, mineFirst, mineFirst + mineCount)), joined(cut(theirs, theirFirst, theirFirst + theirCount)))) {
            parts.add(Kind::Both, change.oldFirst - mineAt, 0, change.newFirst - theirAt);
            parts.add(Kind::Conflict, change.oldCount, 0, change.newCount);
            mineAt = change.oldFirst + change.oldCount;
            theirAt = change.newFirst + change.newCount;
        }
        parts.add(Kind::Both, mineCount - mineAt, 0, theirCount - theirAt);
    }
    parts.add(Kind::Both, end, 0, end);
}

MergePart together(const MergePart& a, const MergePart& b) {
    return {Kind::Conflict, {a.mine.first, a.mine.count + b.mine.count}, {a.base.first, a.base.count + b.base.count},
            {a.theirs.first, a.theirs.count + b.theirs.count}};
}

// Conflicts with hardly a line between them become one, as git has them.
std::vector<MergePart> joinNear(const std::vector<MergePart>& parts) {
    std::vector<MergePart> out;
    for (const MergePart& part : parts) {
        const std::size_t count = out.size();
        const bool near = part.kind == Kind::Conflict && count > 1 && out[count - 2].kind == Kind::Conflict &&
                          (out[count - 1].kind == Kind::Same || out[count - 1].kind == Kind::Both) && out[count - 1].mine.count <= kJoined;
        if (near) {
            const MergePart one = together(together(out[count - 2], out[count - 1]), part);
            out.pop_back();
            out.back() = one;
        } else if (part.kind == Kind::Conflict && count > 0 && out.back().kind == Kind::Conflict) {
            out.back() = together(out.back(), part);
        } else {
            out.push_back(part);
        }
    }
    return out;
}

const Lines& markers() {
    static const Lines lines = {L"<<<<<<<", L"=======", L">>>>>>>"};
    return lines;
}

// A text with plain marker lines and nothing between ||||||| and =======, and which line of the real one each is.
struct Plain {
    Lines lines;
    std::vector<std::size_t> from;
};

Plain plainOf(const std::wstring& text, const Lines& lines) {
    Plain plain;
    std::size_t at = 0;
    const auto upTo = [&](std::size_t line) {
        for (; at < line; ++at) {
            plain.lines.push_back(lines[at]);
            plain.from.push_back(at);
        }
    };
    const auto marker = [&](std::size_t which, std::size_t line) {
        plain.lines.push_back(markers()[which]);
        plain.from.push_back(line);
        at = line + 1;
    };
    for (const Conflict& conflict : findConflicts(text)) {
        upTo(conflict.firstLine);
        marker(0, conflict.firstLine);
        upTo(conflict.mine.line + conflict.mine.lines);
        marker(1, conflict.theirs.line - 1);
        upTo(conflict.lastLine);
        marker(2, conflict.lastLine);
    }
    upTo(lines.size());
    return plain;
}

// Where in a new text the place before line `line` of the old one is. `after`: behind what was put in exactly there.
std::size_t placeOf(const std::vector<LineChange>& changes, std::size_t line, bool after) {
    std::size_t place = line;
    for (const LineChange& change : changes) {
        if (change.oldFirst > line || (change.oldFirst == line && !(change.oldCount == 0 && after))) {
            break;
        }
        place = line >= change.oldFirst + change.oldCount ? change.newFirst + change.newCount + (line - change.oldFirst - change.oldCount)
                                                          : change.newFirst + change.newCount;
    }
    return place;
}

// What a text with conflicts is with one side kept everywhere; false: it has one that can't be settled.
bool keepAll(const Lines& lines, Keep what, Lines& out) {
    std::wstring text = joined(lines);
    const std::vector<Conflict> found = findConflicts(text);
    for (std::size_t i = found.size(); i-- > 0;) {
        if (found[i].unclear) {
            return false;
        }
        const Replacement change = keep(text, found[i], what);
        text.replace(change.offset, change.length, change.text);
    }
    out = splitLines(text);
    return !found.empty();
}

// The markers in there are still those of this conflict, with nothing settled.
bool untouched(const Merge& merge, std::size_t part, const Lines& lines) {
    Lines mine;
    Lines theirs;
    return keepAll(lines, Keep::Mine, mine) && keepAll(lines, Keep::Theirs, theirs) && mine == merge.linesOf(part, MergeSide::Mine) &&
           theirs == merge.linesOf(part, MergeSide::Theirs);
}

std::vector<MergePick> picksOf(const MergePart& part, const std::vector<MergeSide>& sides) {
    std::vector<MergePick> picks;
    for (const MergeSide side : sides) {
        for (std::size_t i = 0; i < part.span(side).count; ++i) {
            picks.push_back({side, i});
        }
    }
    return picks;
}

PartResult resultOf(const Merge& merge, std::size_t at, Lines lines) {
    const MergePart& part = merge.parts[at];
    PartResult result;
    if (part.kind != Kind::Conflict) {
        const bool oneSided = part.kind == Kind::Mine || part.kind == Kind::Theirs;
        result.edited = lines != merge.byItself(at);
        if (oneSided && result.edited && lines == merge.linesOf(at, MergeSide::Base)) {
            result.edited = false;
            result.taken = false;
        }
        result.lines = std::move(lines);
        return result;
    }
    if (untouched(merge, at, lines)) {
        result.settled = false;
        return result;
    }
    using Side = MergeSide;
    result.edited = true;
    for (const std::vector<Side>& sides : {std::vector<Side>{Side::Mine}, {Side::Theirs}, {Side::Mine, Side::Theirs}, {Side::Theirs, Side::Mine}, {}}) {
        const std::vector<MergePick> picks = picksOf(part, sides);
        if (result.edited && merge.picked(at, picks) == lines) {
            result.edited = false;
            result.picks = picks;
        }
    }
    result.lines = std::move(lines);
    return result;
}

// Moves the end of `parts[at]`'s neighbour into it: `lines` of them, or all when they don't say the same in all versions.
// False: there is none.
bool grow(std::vector<MergePart>& parts, std::size_t at, bool before, std::size_t lines) {
    if (before ? at == 0 : at + 1 == parts.size()) {
        return false;
    }
    const std::size_t from = before ? at - 1 : at + 1;
    MergePart moved = parts[from];
    MergePart& left = parts[from];
    if (left.kind == Kind::Same && lines < left.mine.count) {
        const auto part = [&](LineSpan& span) {
            const std::size_t first = before ? span.end() - lines : span.first;
            span.count -= lines;
            span.first += before ? 0 : lines;
            return LineSpan{first, lines};
        };
        moved.mine = part(left.mine);
        moved.base = part(left.base);
        moved.theirs = part(left.theirs);
        parts[at] = before ? together(moved, parts[at]) : together(parts[at], moved);
        return true;
    }
    parts[at] = before ? together(moved, parts[at]) : together(parts[at], moved);
    parts.erase(parts.begin() + static_cast<std::ptrdiff_t>(from));
    return true;
}

}  // namespace

Lines splitLines(const std::wstring& text) {
    Lines lines;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find(L'\n', at);
        end = end == std::wstring::npos ? text.size() : end;
        const std::size_t length = end > at && text[end - 1] == L'\r' ? end - at - 1 : end - at;
        lines.push_back(text.substr(at, length));
        at = end + 1;
    }
    return lines;
}

Lines Merge::linesOf(std::size_t part, MergeSide which) const {
    const LineSpan& span = parts[part].span(which);
    return cut(side(which), span.first, span.end());
}

Lines Merge::byItself(std::size_t part) const {
    return parts[part].kind == Kind::Conflict ? Lines() : linesOf(part, parts[part].kind == Kind::Theirs ? MergeSide::Theirs : MergeSide::Mine);
}

Lines Merge::picked(std::size_t part, const std::vector<MergePick>& picks) const {
    Lines lines;
    for (const MergePick& pick : picks) {
        const LineSpan& span = parts[part].span(pick.side);
        if (pick.line >= span.count) {
            throw std::runtime_error("Merge::picked: not a line of this part");
        }
        lines.push_back(side(pick.side)[span.first + pick.line]);
    }
    return lines;
}

std::vector<MergePart> mergeParts(const Lines& mine, const Lines& base, const Lines& theirs) {
    const std::wstring before = joined(base);
    const std::vector<LineChange> a = changesOf(before, joined(mine));
    const std::vector<LineChange> b = changesOf(before, joined(theirs));
    Parts parts;
    std::size_t i = 0;
    std::size_t k = 0;
    std::size_t at = 0;   // in base
    while (i < a.size() || k < b.size()) {
        // Changes that touch belong together.
        std::size_t from = i < a.size() ? a[i].oldFirst : b[k].oldFirst;
        from = k < b.size() && b[k].oldFirst < from ? b[k].oldFirst : from;
        std::size_t to = from;
        const std::size_t firstMine = i;
        const std::size_t firstTheirs = k;
        for (bool more = true; more;) {
            more = false;
            for (const auto& [changes, next] : {std::pair<const std::vector<LineChange>*, std::size_t*>{&a, &i}, {&b, &k}}) {
                if (*next < changes->size() && (*changes)[*next].oldFirst <= to) {
                    const std::size_t end = (*changes)[*next].oldFirst + (*changes)[*next].oldCount;
                    to = end > to ? end : to;
                    ++*next;
                    more = true;
                }
            }
        }
        parts.add(Kind::Same, from - at, from - at, from - at);
        at = to;
        const auto countIn = [&](const std::vector<LineChange>& changes, std::size_t first, std::size_t end) {
            std::size_t count = to - from;
            for (std::size_t n = first; n < end; ++n) {
                count = count + changes[n].newCount - changes[n].oldCount;
            }
            return count;
        };
        const MergePart last = parts.all.empty() ? MergePart() : parts.all.back();
        const MergePart part{Kind::Conflict, {last.mine.end(), countIn(a, firstMine, i)}, {last.base.end(), to - from}, {last.theirs.end(), countIn(b, firstTheirs, k)}};
        if (firstTheirs == k || firstMine == i) {
            parts.add(firstTheirs == k ? Kind::Mine : Kind::Theirs, part.mine.count, part.base.count, part.theirs.count);
        } else if (equal(mine, part.mine, theirs, part.theirs)) {
            parts.add(Kind::Both, part.mine.count, part.base.count, part.theirs.count);
        } else {
            addConflict(parts, mine, theirs, part);
        }
    }
    parts.add(Kind::Same, base.size() - at, base.size() - at, base.size() - at);
    return joinNear(parts.all);
}

namespace {

// What `now` has for each part of a stretch.
void readParts(Merge& merge, const Lines& now) {
    if (merge.parts.empty()) {
        if (!now.empty()) {
            merge.parts.push_back({});
            merge.results.push_back({now, true, true, true, {}});
        }
        return;
    }
    const Plain plain = plainOf(joined(now), now);
    const std::wstring plainText = joined(plain.lines);

    // The real lines of a stretch of the plain ones.
    const auto real = [&](std::size_t from, std::size_t to) {
        return from < to ? cut(now, plain.from[from], to < plain.from.size() ? plain.from[to] : now.size()) : Lines();
    };

    std::vector<LineChange> changes;
    std::vector<LineSpan> places;   // of each part in the text git would write
    for (std::size_t round = 0;; ++round) {
        Lines written;
        places.clear();
        for (std::size_t i = 0; i < merge.parts.size(); ++i) {
            const std::size_t first = written.size();
            if (merge.parts[i].kind == Kind::Conflict) {
                written.push_back(markers()[0]);
                append(written, merge.linesOf(i, MergeSide::Mine));
                written.push_back(markers()[1]);
                append(written, merge.linesOf(i, MergeSide::Theirs));
                written.push_back(markers()[2]);
            } else {
                append(written, merge.byItself(i));
            }
            places.push_back({first, written.size() - first});
        }
        changes = changesOf(joined(written), plainText);
        if (round == kMostRounds) {
            break;
        }
        // git's conflict can begin a few lines before this one, or end after it: then this one gets them too.
        bool grown = false;
        for (std::size_t i = 0; i < merge.parts.size() && !grown; ++i) {
            const LineSpan& place = places[i];
            if (merge.parts[i].kind != Kind::Conflict) {
                continue;
            }
            const Lines there = real(placeOf(changes, place.first, false), placeOf(changes, place.end(), true));
            const bool other = hasMarkers(there) && !untouched(merge, i, there);
            for (const LineChange& change : changes) {
                const std::size_t end = change.oldFirst + change.oldCount;
                const bool across = change.newCount > 0 && end > place.first && change.oldFirst < place.end();
                const bool beside = other && change.oldCount > 0 && (end == place.first || change.oldFirst == place.end());   // it is inside the markers
                if (!across && !beside) {
                    continue;
                }
                if (change.oldFirst < place.first) {
                    grown = grow(merge.parts, i, true, place.first - change.oldFirst);
                } else if (end > place.end()) {
                    grown = grow(merge.parts, i, false, end - place.end());
                }
                if (grown) {
                    break;
                }
            }
        }
        if (!grown) {
            break;
        }
        merge.parts = joinNear(merge.parts);
    }

    std::size_t at = 0;
    for (std::size_t i = 0; i < merge.parts.size(); ++i) {
        const std::size_t end = places[i].end();
        const bool last = i + 1 == merge.parts.size();
        const std::size_t looseEnd = last ? plain.lines.size() : placeOf(changes, end, true);
        std::size_t to = looseEnd;
        if (!last && merge.parts[i].kind == Kind::Conflict) {
            // Lines put in right behind it are the next part's, unless they belong to its markers.
            const std::size_t tight = placeOf(changes, end, false);
            to = tight >= at && (!hasMarkers(real(at, looseEnd)) || untouched(merge, i, real(at, tight))) ? tight : looseEnd;
        }
        if (!last && merge.parts[i].kind != Kind::Conflict && merge.parts[i + 1].kind == Kind::Conflict) {
            const std::size_t tight = placeOf(changes, end, false);
            const std::size_t next = i + 2 == merge.parts.size() ? plain.lines.size() : placeOf(changes, places[i + 1].end(), true);
            if (tight >= at && tight < looseEnd && next >= looseEnd && !untouched(merge, i + 1, real(looseEnd, next)) && untouched(merge, i + 1, real(tight, next))) {
                to = tight;
            }
        }
        if (!last && merge.parts[i].kind != Kind::Conflict && places[i + 1].count == 0 && merge.parts[i + 1].kind != Kind::Conflict) {
            // Lines a side took out are there again: they are that part's.
            const std::size_t tight = placeOf(changes, end, false);
            to = tight >= at && tight < to && real(tight, to) == merge.linesOf(i + 1, MergeSide::Base) ? tight : to;
        }
        to = to < at ? at : to;
        merge.results.push_back(resultOf(merge, i, real(at, to)));
        at = to;
    }
}

// A conflict as git wrote it, with nothing settled: where its lines are in each version isn't a guess.
struct Known {
    std::size_t firstLine = 0;   // in the file as it is
    std::size_t endLine = 0;
    std::size_t mine = 0;        // how many lines
    std::size_t theirs = 0;
    std::vector<std::size_t> mineAt;   // where they may start: more than one place only when there are none
    std::vector<std::size_t> theirsAt;
};

void addOnce(std::vector<std::size_t>& to, std::size_t place) {
    if (std::find(to.begin(), to.end(), place) == to.end()) {
        to.push_back(place);
    }
}

std::vector<Known> knownConflicts(const Merge& merge, const Lines& now) {
    std::vector<Known> known;
    const std::vector<Conflict> found = findConflicts(joined(now));
    if (found.empty() || std::any_of(found.begin(), found.end(), [](const Conflict& conflict) { return conflict.unclear; })) {
        return known;
    }
    for (const Conflict& conflict : found) {
        known.push_back({conflict.firstLine, conflict.lastLine + 1, conflict.mine.lines, conflict.theirs.lines, {}, {}});
    }
    for (const MergeSide which : {MergeSide::Mine, MergeSide::Theirs}) {
        // The file with that side kept everywhere, against that side's.
        const bool isMine = which == MergeSide::Mine;
        Lines kept;
        std::vector<std::size_t> starts;
        std::size_t at = 0;
        for (const Conflict& conflict : found) {
            const Conflict::Part& part = isMine ? conflict.mine : conflict.theirs;
            append(kept, cut(now, at, conflict.firstLine));
            starts.push_back(kept.size());
            append(kept, cut(now, part.line, part.line + part.lines));
            at = conflict.lastLine + 1;
        }
        append(kept, cut(now, at, now.size()));
        const Lines& side = merge.side(which);
        const std::vector<LineChange> changes = changesOf(joined(kept), joined(side));
        for (std::size_t i = 0; i < known.size(); ++i) {
            const LineSpan span{starts[i], isMine ? known[i].mine : known[i].theirs};
            for (const bool after : {false, true}) {
                const std::size_t place = placeOf(changes, span.first, after);
                if (place + span.count <= side.size() && equal(kept, span, side, {place, span.count})) {
                    addOnce(isMine ? known[i].mineAt : known[i].theirsAt, place);
                }
            }
        }
    }
    known.erase(std::remove_if(known.begin(), known.end(), [](const Known& one) { return one.mineAt.empty() || one.theirsAt.empty(); }), known.end());
    return known;
}

Merge stretchOf(const Merge& merge, const LineSpan& mine, const LineSpan& base, const LineSpan& theirs) {
    Merge out;
    out.mine = cut(merge.mine, mine.first, mine.end());
    out.base = cut(merge.base, base.first, base.end());
    out.theirs = cut(merge.theirs, theirs.first, theirs.end());
    out.parts = mergeParts(out.mine, out.base, out.theirs);
    return out;
}

}  // namespace

Merge readMerge(const std::wstring& mine, const std::wstring& base, const std::wstring& theirs, const std::wstring& current) {
    Merge merge;
    merge.mine = splitLines(mine);
    merge.base = splitLines(base);
    merge.theirs = splitLines(theirs);
    merge.endsWithBreak = current.empty() || current.back() == L'\n';
    const Lines now = splitLines(current);
    const std::vector<Known> known = knownConflicts(merge, now);
    const std::vector<LineChange> mineToBase = changesOf(joined(merge.mine), joined(merge.base));
    const std::vector<LineChange> theirsToBase = changesOf(joined(merge.theirs), joined(merge.base));
    const auto inBase = [&](std::size_t mineLine, std::size_t theirLine) {
        std::vector<std::size_t> places;
        for (const bool after : {false, true}) {
            addOnce(places, placeOf(mineToBase, mineLine, after));
            addOnce(places, placeOf(theirsToBase, theirLine, after));
        }
        return places;
    };
    LineSpan mineSpan;      // up to where the parts go
    LineSpan baseSpan;
    LineSpan theirSpan;
    std::size_t line = 0;   // in `now`
    const auto take = [&](const std::vector<MergePart>& parts, const std::vector<PartResult>& results) {
        for (MergePart part : parts) {
            part.mine.first += mineSpan.first;
            part.base.first += baseSpan.first;
            part.theirs.first += theirSpan.first;
            merge.parts.push_back(part);
        }
        merge.results.insert(merge.results.end(), results.begin(), results.end());
    };
    for (std::size_t i = 0; i <= known.size(); ++i) {
        const bool last = i == known.size();
        const std::size_t until = last ? now.size() : known[i].firstLine;
        // Of the places where the next conflict may start in the other versions, the ones that leave least to explain.
        const std::wstring there = joined(cut(now, line, until));
        const std::vector<std::size_t> starts = i == 0 ? std::vector<std::size_t>{0} : inBase(mineSpan.first, theirSpan.first);
        Merge best;
        LineSpan ends[3];
        std::size_t bestStart = 0;
        std::size_t least = static_cast<std::size_t>(-1);
        for (const std::size_t mineEnd : last ? std::vector<std::size_t>{merge.mine.size()} : known[i].mineAt) {
            for (const std::size_t theirEnd : last ? std::vector<std::size_t>{merge.theirs.size()} : known[i].theirsAt) {
                for (const std::size_t baseEnd : last ? std::vector<std::size_t>{merge.base.size()} : inBase(mineEnd, theirEnd)) {
                    for (const std::size_t start : starts) {
                        if (mineEnd < mineSpan.first || theirEnd < theirSpan.first || start < baseSpan.first || baseEnd < start || least == 0) {
                            continue;
                        }
                        Merge stretch = stretchOf(merge, {mineSpan.first, mineEnd - mineSpan.first}, {start, baseEnd - start}, {theirSpan.first, theirEnd - theirSpan.first});
                        Lines written;
                        std::size_t left = 0;
                        for (std::size_t k = 0; k < stretch.parts.size(); ++k) {
                            append(written, stretch.byItself(k));
                            left += stretch.parts[k].kind == Kind::Conflict ? 1 : 0;
                        }
                        for (const LineChange& change : changesOf(joined(written), there)) {
                            left += change.oldCount + change.newCount;
                        }
                        if (left < least) {
                            least = left;
                            best = std::move(stretch);
                            bestStart = start;
                            ends[0] = {mineEnd, 0};
                            ends[1] = {baseEnd, 0};
                            ends[2] = {theirEnd, 0};
                        }
                    }
                }
            }
        }
        if (least == static_cast<std::size_t>(-1)) {
            // They aren't in the same order in all versions: without them.
            merge.parts = mergeParts(merge.mine, merge.base, merge.theirs);
            merge.results.clear();
            readParts(merge, now);
            break;
        }
        if (i > 0) {
            MergePart& conflict = merge.parts.back();
            conflict.base.count = bestStart - conflict.base.first;
            baseSpan.first = bestStart;
        }
        readParts(best, cut(now, line, until));
        take(best.parts, best.results);
        mineSpan = ends[0];
        baseSpan = ends[1];
        theirSpan = ends[2];
        if (!last) {
            merge.parts.push_back({Kind::Conflict, {mineSpan.first, known[i].mine}, {baseSpan.first, 0}, {theirSpan.first, known[i].theirs}});
            merge.results.push_back({{}, false, true, false, {}});
            mineSpan.first += known[i].mine;
            theirSpan.first += known[i].theirs;
            line = known[i].endLine;
        }
    }
    return merge;
}

bool hasMarkers(const Lines& lines) {
    return !findConflicts(joined(lines)).empty();
}

std::wstring markedText(const Merge& merge, std::size_t part, const std::wstring& mineLabel, const std::wstring& theirsLabel) {
    return markers()[0] + L" " + mineLabel + L"\n" + joined(merge.linesOf(part, MergeSide::Mine)) + markers()[1] + L"\n" +
           joined(merge.linesOf(part, MergeSide::Theirs)) + markers()[2] + L" " + theirsLabel + L"\n";
}

std::wstring mergedText(const Merge& merge, const std::vector<PartResult>& results, const std::wstring& mineLabel, const std::wstring& theirsLabel) {
    std::wstring text;
    for (std::size_t i = 0; i < merge.parts.size(); ++i) {
        const bool open = merge.parts[i].kind == Kind::Conflict && !results[i].settled;
        text += open ? markedText(merge, i, mineLabel, theirsLabel) : joined(results[i].lines);
    }
    if (!merge.endsWithBreak && !text.empty()) {
        text.pop_back();
    }
    return text;
}

std::wstring mergedText(const std::wstring& mine, const std::wstring& base, const std::wstring& theirs, const std::wstring& mineLabel, const std::wstring& theirsLabel) {
    Merge merge;
    merge.mine = splitLines(mine);
    merge.base = splitLines(base);
    merge.theirs = splitLines(theirs);
    merge.parts = mergeParts(merge.mine, merge.base, merge.theirs);
    merge.endsWithBreak = mine.empty() || mine.back() == L'\n';
    std::vector<PartResult> results(merge.parts.size());
    for (std::size_t i = 0; i < results.size(); ++i) {
        results[i].lines = merge.byItself(i);
        results[i].settled = merge.parts[i].kind != Kind::Conflict;
    }
    return mergedText(merge, results, mineLabel, theirsLabel);
}

void addPick(std::vector<MergePick>& picks, MergePick pick) {
    auto at = picks.end();
    for (auto it = picks.begin(); it != picks.end(); ++it) {
        if (it->side == pick.side && it->line < pick.line) {
            at = it + 1;
        } else if (it->side == pick.side && it->line > pick.line) {
            at = at == picks.end() ? it : at;
            break;
        }
    }
    picks.insert(at, pick);
}

bool allPicked(const MergePart& part, const std::vector<MergePick>& picks, MergeSide side) {
    const std::size_t count = static_cast<std::size_t>(std::count_if(picks.begin(), picks.end(), [side](const MergePick& pick) { return pick.side == side; }));
    return count > 0 && count == part.span(side).count;
}

bool pickedTwice(const Merge& merge, std::size_t part, const std::vector<MergePick>& picks) {
    const auto has = [&](MergeSide side, std::size_t line) { return std::find(picks.begin(), picks.end(), MergePick{side, line}) != picks.end(); };
    const Lines mine = merge.linesOf(part, MergeSide::Mine);
    const Lines theirs = merge.linesOf(part, MergeSide::Theirs);
    for (const AlignedLine& line : align(joined(mine), joined(theirs)).lines) {
        if (line.kind != AlignedLine::Kind::Removed && line.kind != AlignedLine::Kind::Added && has(MergeSide::Mine, line.oldLine) &&
            has(MergeSide::Theirs, line.newLine) && isTelling(mine[line.oldLine])) {
            return true;
        }
    }
    return false;
}

MergePane paneOf(const Merge& merge, MergeSide side, bool withBase) {
    MergePane pane;
    const auto add = [&](MergePane::RowKind kind, std::size_t part, std::size_t line = 0, std::size_t number = 0, const std::wstring& text = {}) {
        pane.rows.push_back({kind, part, line, number, pane.text.size()});
        pane.text += text;
        pane.text += L'\n';
    };
    for (std::size_t i = 0; i < merge.parts.size(); ++i) {
        const MergePart& part = merge.parts[i];
        const LineSpan& span = part.span(side);
        pane.firstRow.push_back(pane.rows.size());
        if (part.kind == Kind::Conflict) {
            add(MergePane::RowKind::Head, i);
        }
        const std::size_t firstLine = pane.rows.size();
        for (std::size_t k = 0; k < span.count; ++k) {
            add(MergePane::RowKind::Line, i, k, span.first + k + 1, merge.side(side)[span.first + k]);
        }
        const bool changed = (part.kind == Kind::Mine && side == MergeSide::Mine) || (part.kind == Kind::Theirs && side == MergeSide::Theirs);
        if (changed && span.count == 0) {
            add(MergePane::RowKind::Gone, i);
        }
        std::size_t height = part.mine.count > part.theirs.count ? part.mine.count : part.theirs.count;
        height = withBase && part.base.count > height ? part.base.count : height;
        const bool goneRow = (part.kind == Kind::Mine && part.mine.count == 0) || (part.kind == Kind::Theirs && part.theirs.count == 0);
        height = goneRow && height == 0 ? 1 : height;
        while (pane.rows.size() - firstLine < height) {
            add(MergePane::RowKind::Filler, i);
        }
        if (side == MergeSide::Base || span.count == 0 || part.base.count == 0 || !(changed || part.kind == Kind::Conflict || part.kind == Kind::Both)) {
            continue;
        }
        const Lines before = merge.linesOf(i, MergeSide::Base);
        const Lines after = merge.linesOf(i, side);
        for (const AlignedLine& line : align(joined(before), joined(after)).lines) {
            if (line.kind != AlignedLine::Kind::Modified || before[line.oldLine].size() > kLongestCompared || after[line.newLine].size() > kLongestCompared) {
                continue;
            }
            for (const auto& [at, length] : wordChanges(before[line.oldLine], after[line.newLine]).after) {
                pane.words.push_back({pane.rows[firstLine + line.newLine].offset + at, length});
            }
        }
    }
    return pane;
}

}  // namespace git
