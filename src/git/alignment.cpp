#include <git/alignment.h>

#include <claudepanel/text_diff.h>

#include "words.h"

#include <cstdint>
#include <unordered_map>
#include <utility>

namespace git {

using claudepanel::TextDiff;

namespace {

using Kind = AlignedLine::Kind;

class Aligner {
public:
    Aligner(const std::wstring& before, const std::wstring& after)
        : old_(TextDiff::splitLines(before)), now_(TextDiff::splitLines(after)), changes_(changesOf(before, after)) {
        oldKeys_ = keysOf(old_);
        nowKeys_ = keysOf(now_);
        oldWords_.resize(old_.size());
        nowWords_.resize(now_.size());
    }

    Alignment run() {
        std::size_t i = 0;
        std::size_t j = 0;
        for (const LineChange& part : parts()) {
            for (; i < part.oldFirst; ++i, ++j) {
                add(Kind::Same, i, j);
            }
            alignPart(part);
            i = part.oldFirst + part.oldCount;
            j = part.newFirst + part.newCount;
        }
        for (; i < old_.size(); ++i, ++j) {
            add(Kind::Same, i, j);
        }
        findChanges();
        return std::move(result_);
    }

private:
    static constexpr std::size_t kTrivial = 3;                // characters; a shorter line ("}") says little about where it belongs
    static constexpr std::size_t kSolid = 3;                  // unchanged lines in a row that aren't trivial: they are in place
    static constexpr std::size_t kLargestTable = 4000000;     // old lines times new ones
    static constexpr std::size_t kMostComparing = 20000000;   // old words times new ones, in lines that may belong together
    static constexpr std::size_t kLongestLine = 2000;         // characters; a longer one is only compared as a whole
    static constexpr float kSimilar = 0.45f;                  // of the words the same, by weight: the line became the other
    static constexpr float kSimilarJoined = 0.6f;             // the same for a line and several together
    static constexpr std::size_t kMostJoined = 60;            // lines

    struct Key {
        std::size_t id = 0;       // equal for lines that differ only in the spaces around them
        std::size_t length = 0;   // without those
    };
    struct Known {
        std::size_t id = 0;       // equal for equal words
        std::size_t weight = 0;   // a name says more than a bracket
    };
    using Pairs = std::vector<std::pair<std::size_t, std::size_t>>;
    struct Match {
        std::size_t oldLine = 0;
        std::size_t newLine = 0;
        std::size_t oldCount = 1;   // one of them is 1
        std::size_t newCount = 1;
        float weight = 0.0f;
    };

    std::vector<Key> keysOf(const std::vector<std::wstring>& lines) {
        std::vector<Key> keys;
        keys.reserve(lines.size());
        for (const std::wstring& line : lines) {
            const std::wstring text = trimmed(line);
            keys.push_back({ids_.emplace(text, ids_.size()).first->second, text.size()});
        }
        return keys;
    }

    static std::wstring trimmed(const std::wstring& line) {
        const std::size_t from = indentOf(line);
        std::size_t to = line.size();
        while (to > from && (line[to - 1] == L' ' || line[to - 1] == L'\t')) {
            --to;
        }
        return line.substr(from, to - from);
    }

    // The exact changes, joined where what is between them may only look unchanged: a brace that is another one's.
    std::vector<LineChange> parts() const {
        std::vector<LineChange> parts;
        for (const LineChange& change : changes_) {
            if (!parts.empty()) {
                LineChange& last = parts.back();
                std::size_t telling = 0;
                for (std::size_t j = last.newFirst + last.newCount; j < change.newFirst; ++j) {
                    telling += nowKeys_[j].length >= kTrivial ? 1 : 0;
                }
                if (telling < kSolid) {
                    last.oldCount = change.oldFirst + change.oldCount - last.oldFirst;
                    last.newCount = change.newFirst + change.newCount - last.newFirst;
                    continue;
                }
            }
            parts.push_back(change);
        }
        return parts;
    }

    void add(Kind kind, std::size_t oldLine, std::size_t newLine) { result_.lines.push_back({kind, oldLine, newLine}); }

    void alignPart(const LineChange& part) {
        const std::size_t oldEnd = part.oldFirst + part.oldCount;
        const std::size_t newEnd = part.newFirst + part.newCount;
        std::size_t i = part.oldFirst;
        std::size_t j = part.newFirst;
        for (const auto& [x, y] : sameText(part)) {
            alignRest(i, x, j, y);
            const bool behind = old_[x].compare(indentOf(old_[x]), std::wstring::npos, now_[y], indentOf(now_[y]), std::wstring::npos) != 0;
            add(old_[x] == now_[y] ? Kind::Same : behind ? Kind::Modified : Kind::Reindented, x, y);
            i = x + 1;
            j = y + 1;
        }
        alignRest(i, oldEnd, j, newEnd);
    }

    // The lines that say the same, whatever the spaces around them.
    Pairs sameText(const LineChange& part) const {
        if (part.oldCount == 0 || part.newCount == 0) {
            return {};
        }
        if (part.oldCount * part.newCount > kLargestTable) {
            return sameTextByEdits(part);
        }
        Pairs pairs = heaviest<std::uint32_t>(part.oldCount, part.newCount, [this, &part](std::size_t i, std::size_t j) -> std::uint32_t {
            const std::size_t x = part.oldFirst + i;
            const std::size_t y = part.newFirst + j;
            const Key& key = oldKeys_[x];
            if (key.id != nowKeys_[y].id) {
                return 0;
            }
            constexpr std::uint32_t kBlank = 1;
            constexpr std::uint32_t kLittle = 2;
            constexpr std::uint32_t kMuch = 9;
            return (key.length == 0 ? kBlank : key.length < kTrivial ? kLittle : kMuch) + (old_[x] == now_[y] ? 1 : 0);
        });
        moveBy(pairs, part.oldFirst, part.newFirst);
        return pairs;
    }

    static void moveBy(Pairs& pairs, std::size_t oldLines, std::size_t newLines) {
        for (auto& [x, y] : pairs) {
            x += oldLines;
            y += newLines;
        }
    }

    Pairs sameTextByEdits(const LineChange& part) const {
        const auto textOf = [](const std::vector<std::wstring>& lines, std::size_t first, std::size_t count) {
            std::wstring text;
            for (std::size_t i = first; i < first + count; ++i) {
                text += trimmed(lines[i]) + L"\n";
            }
            return text;
        };
        Pairs pairs;
        for (const TextDiff::Line& line : TextDiff::diff(textOf(old_, part.oldFirst, part.oldCount), textOf(now_, part.newFirst, part.newCount))) {
            if (line.kind == TextDiff::Line::Kind::Same) {
                pairs.emplace_back(part.oldFirst + line.oldLine - 1, part.newFirst + line.newLine - 1);
            }
        }
        return pairs;
    }

    // Lines [i, oldEnd) and [j, newEnd), of which none say the same: those that are alike became each other.
    void alignRest(std::size_t i, std::size_t oldEnd, std::size_t j, std::size_t newEnd) {
        for (const Match& match : alike(i, oldEnd, j, newEnd)) {
            addLines(i, match.oldLine, j, match.newLine);
            result_.lines.push_back({Kind::Modified, match.oldLine, match.newLine, match.oldCount, match.newCount});
            i = match.oldLine + 1;
            j = match.newLine + 1;
            addLines(i, match.oldLine + match.oldCount, j, match.newLine + match.newCount);
            i = match.oldLine + match.oldCount;
            j = match.newLine + match.newCount;
        }
        addLines(i, oldEnd, j, newEnd);
    }

    void addLines(std::size_t i, std::size_t oldEnd, std::size_t j, std::size_t newEnd) {
        for (; i < oldEnd; ++i) {
            add(Kind::Removed, i, j);
        }
        for (; j < newEnd; ++j) {
            add(Kind::Added, i, j);
        }
    }

    std::vector<Match> alike(std::size_t oldFirst, std::size_t oldEnd, std::size_t newFirst, std::size_t newEnd) {
        std::vector<Match> matches;
        if (oldFirst == oldEnd || newFirst == newEnd) {
            return matches;
        }
        std::size_t oldWords = 0;
        std::size_t newWords = 0;
        for (std::size_t i = oldFirst; i < oldEnd; ++i) {
            oldWords += wordsIn(old_, oldWords_, i).size() + 1;
        }
        for (std::size_t j = newFirst; j < newEnd; ++j) {
            newWords += wordsIn(now_, nowWords_, j).size() + 1;
        }
        const std::size_t oldCount = oldEnd - oldFirst;
        const std::size_t newCount = newEnd - newFirst;
        if (oldWords * newWords > kMostComparing) {
            for (std::size_t i = 0; oldCount == newCount && i < oldCount; ++i) {   // too much for every pair: by position
                if (similarity(oldFirst + i, newFirst + i) >= kSimilar) {
                    matches.push_back({oldFirst + i, newFirst + i});
                }
            }
            return matches;
        }
        // The most weight from (i, j) to the end, with the match that starts there: none has a weight of 0.
        const std::size_t width = newCount + 1;
        std::vector<float> best((oldCount + 1) * width, 0.0f);
        std::unordered_map<std::size_t, Match> from;
        for (std::size_t i = oldCount; i-- > 0;) {
            for (std::size_t j = newCount; j-- > 0;) {
                float& most = best[i * width + j];
                const float down = best[(i + 1) * width + j];
                const float right = best[i * width + j + 1];
                most = down > right ? down : right;
                const std::size_t x = oldFirst + i;
                const std::size_t y = newFirst + j;
                const float single = similarity(x, y);
                Match candidates[] = {{x, y, 1, 1, single >= kSimilar ? single : 0.0f}, {x, y}, {x, y}};
                if (!oldWords_[x].empty() && !nowWords_[y].empty() && oldWords_[x].front().id == nowWords_[y].front().id) {
                    candidates[1].weight = joined(oldWords_[x], nowWords_, y, newEnd, single, candidates[1].newCount);
                    candidates[2].weight = joined(nowWords_[y], oldWords_, x, oldEnd, single, candidates[2].oldCount);
                }
                for (const Match& match : candidates) {
                    const float all = match.weight + best[(i + match.oldCount) * width + j + match.newCount];
                    if (match.weight > 0.0f && all >= most) {
                        most = all;
                        from[i * width + j] = match;
                    }
                }
            }
        }
        for (std::size_t i = 0, j = 0; i < oldCount && j < newCount;) {
            const auto match = from.find(i * width + j);
            if (match != from.end()) {
                matches.push_back(match->second);
                i += match->second.oldCount;
                j += match->second.newCount;
            } else if (best[i * width + j] == best[(i + 1) * width + j]) {
                ++i;
            } else {
                ++j;
            }
        }
        return matches;
    }

    // How much `line` says the same as the lines from `first` on together, for the count that makes it the most; 0 when that isn't
    // enough, or no more than `single`, what the first says alone.
    float joined(const std::vector<Known>& line, const std::vector<std::vector<Known>>& lines, std::size_t first, std::size_t end, float single,
                 std::size_t& count) {
        const std::size_t weight = weightOf(line);
        std::size_t together = 0;
        float most = single;
        row_.assign(line.size() + 1, 0);
        for (std::size_t at = first; at < end && at - first < kMostJoined; ++at) {
            together += weightOf(lines[at]);
            if (static_cast<float>(weight) < kSimilarJoined * static_cast<float>(together)) {
                break;
            }
            addToRow(lines[at], line);
            const float same = static_cast<float>(row_.back()) / static_cast<float>(weight > together ? weight : together);
            if (at > first && same > most) {
                most = same;
                count = at - first + 1;
            }
        }
        return count > 1 && most >= kSimilarJoined ? most : 0.0f;
    }

    const std::vector<Known>& wordsIn(const std::vector<std::wstring>& lines, std::vector<std::vector<Known>>& all, std::size_t line) {
        constexpr std::size_t kName = 3;
        std::vector<Known>& words = all[line];
        if (words.empty() && lines[line].size() <= kLongestLine) {
            for (const Word& word : wordsOf(lines[line])) {
                if (!word.space) {
                    const std::size_t id = wordIds_.emplace(lines[line].substr(word.offset, word.length), wordIds_.size()).first->second;
                    words.push_back({id, word.letters ? kName : 1});
                }
            }
        }
        return words;
    }

    // The part of the longer line's words that both have, in order.
    float similarity(std::size_t oldLine, std::size_t newLine) {
        const std::vector<Known>& a = oldWords_[oldLine];
        const std::vector<Known>& b = nowWords_[newLine];
        const std::size_t old = weightOf(a);
        const std::size_t now = weightOf(b);
        const std::size_t longer = old > now ? old : now;
        const std::size_t shorter = old > now ? now : old;
        if (longer == 0 || static_cast<float>(shorter) < kSimilar * static_cast<float>(longer)) {
            return 0.0f;
        }
        row_.assign(b.size() + 1, 0);
        addToRow(a, b);
        return static_cast<float>(row_.back()) / static_cast<float>(longer);
    }

    static std::size_t weightOf(const std::vector<Known>& words) {
        std::size_t all = 0;
        for (const Known& word : words) {
            all += word.weight;
        }
        return all;
    }

    // row_: the weight of what all the words so far and the first j of `b` both have, in order.
    void addToRow(const std::vector<Known>& a, const std::vector<Known>& b) {
        for (const Known& word : a) {
            std::size_t diagonal = 0;
            for (std::size_t j = 0; j < b.size(); ++j) {
                const std::size_t above = row_[j + 1];
                row_[j + 1] = word.id == b[j].id ? diagonal + word.weight : above > row_[j] ? above : row_[j];
                diagonal = above;
            }
        }
    }

    void findChanges() {
        const std::vector<AlignedLine>& lines = result_.lines;
        bool open = false;
        for (std::size_t at = 0; at < lines.size(); ++at) {
            const AlignedLine& line = lines[at];
            if (line.kind == Kind::Same && !(open && amongReindented(at))) {
                open = false;
                continue;
            }
            if (!open) {
                result_.changes.push_back({line.oldLine, 0, line.newLine, 0});
                open = true;
            }
            result_.changes.back().oldCount += line.kind == Kind::Added ? 0 : 1;
            result_.changes.back().newCount += line.kind == Kind::Removed ? 0 : 1;
        }
    }

    // A blank line, or one of several, with re-indented ones above and below.
    bool amongReindented(std::size_t at) const {
        const std::vector<AlignedLine>& lines = result_.lines;
        const auto blank = [this, &lines](std::size_t i) { return lines[i].kind == Kind::Same && nowKeys_[lines[i].newLine].length == 0; };
        std::size_t first = at;
        while (first > 0 && blank(first)) {
            --first;
        }
        std::size_t last = at;
        while (last + 1 < lines.size() && blank(last)) {
            ++last;
        }
        return lines[first].kind == Kind::Reindented && lines[last].kind == Kind::Reindented;
    }

    std::vector<std::wstring> old_;
    std::vector<std::wstring> now_;
    std::vector<LineChange> changes_;
    std::unordered_map<std::wstring, std::size_t> ids_;
    std::vector<Key> oldKeys_;
    std::vector<Key> nowKeys_;
    std::unordered_map<std::wstring, std::size_t> wordIds_;
    std::vector<std::vector<Known>> oldWords_;   // by line, once asked for
    std::vector<std::vector<Known>> nowWords_;
    std::vector<std::size_t> row_;
    Alignment result_;
};

}  // namespace

std::size_t indentOf(const std::wstring& line) {
    const std::size_t at = line.find_first_not_of(L" \t");
    return at == std::wstring::npos ? line.size() : at;
}

Alignment align(const std::wstring& before, const std::wstring& after) {
    return Aligner(before, after).run();
}

}  // namespace git
