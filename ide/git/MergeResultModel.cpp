#include "MergeResultModel.h"

#include <newui/utils.h>

#include <algorithm>
#include <stdexcept>

namespace codetools
{
    using newui::text::HistoryTextModel;
    using newui::text::TextRange;

    namespace
    {
        std::u16string textOf(const git::Lines& lines)
        {
            std::wstring text;
            for (const std::wstring& line : lines)
            {
                text += line;
                text += L'\n';
            }
            return newui::fromWide(text);
        }
    }

    void MergeResultModel::load(git::Merge merge)
    {
        merge_ = std::move(merge);
        places_.clear();
        std::u16string text;
        for (std::size_t i = 0; i < merge_.parts.size(); ++i)
        {
            const git::PartResult& result = merge_.results[i];
            text += isConflict(i) ? u"\n" : u"";
            Place place;
            place.start = text.size();
            place.settled = result.settled;
            place.taken = result.taken;
            place.edited = result.edited;
            place.marked = isConflict(i) && result.edited && git::hasMarkers(result.lines);
            place.picks = result.picks;
            places_.push_back(std::move(place));
            text += textOf(result.lines);
        }
        setMaxUndoSteps(kMostSteps);
        HistoryTextModel::setText(text);
        clearHistory();
        markClean();
        states_.assign(1, places_);
        onPlacesChanged(*this);
    }

    std::size_t MergeResultModel::openCount() const
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < places_.size(); ++i)
        {
            count += isOpen(i) ? 1 : 0;
        }
        return count;
    }

    std::size_t MergeResultModel::endOffset(std::size_t part) const
    {
        return part + 1 < places_.size() ? firstOffset(part + 1) : length();
    }

    std::size_t MergeResultModel::partAt(std::size_t offset) const
    {
        std::size_t at = 0;
        for (std::size_t i = 0; i < places_.size() && firstOffset(i) <= offset; ++i)
        {
            at = i;
        }
        return at;
    }

    git::Lines MergeResultModel::linesOf(std::size_t part) const
    {
        const std::size_t start = places_[part].start;
        return git::splitLines(newui::toWideString(snapshot().substring(start, endOffset(part) - start)));
    }

    std::wstring MergeResultModel::shownText() const
    {
        const newui::text::PieceTree text = snapshot();
        std::wstring shown;
        for (std::size_t i = 0; i < places_.size(); ++i)
        {
            shown += newui::toWideString(text.substring(places_[i].start, endOffset(i) - places_[i].start));
        }
        return shown;
    }

    std::wstring MergeResultModel::savedText(const std::wstring& mineLabel, const std::wstring& theirsLabel) const
    {
        const newui::text::PieceTree text = snapshot();
        std::wstring saved;
        for (std::size_t i = 0; i < places_.size(); ++i)
        {
            if (places_[i].settled)
            {
                saved += newui::toWideString(text.substring(places_[i].start, endOffset(i) - places_[i].start));
                continue;
            }
            saved += (saved.empty() || saved.back() == L'\n' ? L"" : L"\n") + git::markedText(merge_, i, mineLabel, theirsLabel);
        }
        if (!merge_.endsWithBreak && !saved.empty() && saved.back() == L'\n')
        {
            saved.pop_back();
        }
        return saved;
    }

    bool MergeResultModel::untyped(std::size_t part)
    {
        if (places_[part].edited)
        {
            onRefused(*this, "You typed in this one: Start Over first, so that nothing is lost");
        }
        return !places_[part].edited;
    }

    void MergeResultModel::takeSide(std::size_t part, git::MergeSide side)
    {
        if (!untyped(part))
        {
            return;
        }
        Place state = places_[part];
        const bool all = git::allPicked(merge_.parts[part], state.picks, side);
        state.picks.erase(std::remove_if(state.picks.begin(), state.picks.end(), [side](const git::MergePick& pick) { return pick.side == side; }), state.picks.end());
        const std::size_t count = merge_.parts[part].span(side).count;
        for (std::size_t i = 0; i < count && !all; ++i)
        {
            state.picks.push_back({ side, i });
        }
        state.settled = !state.picks.empty() || (count == 0 && !state.settled);   // a side without lines: it takes them out
        set(part, state, merge_.picked(part, state.picks));
    }

    void MergeResultModel::takeLine(std::size_t part, git::MergePick pick)
    {
        if (!untyped(part))
        {
            return;
        }
        Place state = places_[part];
        const auto at = std::find(state.picks.begin(), state.picks.end(), pick);
        if (at != state.picks.end())
        {
            state.picks.erase(at);
        }
        else
        {
            git::addPick(state.picks, pick);
        }
        state.settled = !state.picks.empty();
        set(part, state, merge_.picked(part, state.picks));
    }

    void MergeResultModel::swapSides(std::size_t part)
    {
        Place state = places_[part];
        if (!untyped(part) || state.picks.empty())
        {
            return;
        }
        const git::MergeSide first = state.picks.front().side;
        std::stable_partition(state.picks.begin(), state.picks.end(), [first](const git::MergePick& pick) { return pick.side != first; });
        set(part, state, merge_.picked(part, state.picks));
    }

    void MergeResultModel::leaveEmpty(std::size_t part)
    {
        set(part, Place(), {});
    }

    void MergeResultModel::startOver(std::size_t part)
    {
        Place state;
        state.settled = false;
        set(part, state, {});
    }

    void MergeResultModel::put(std::size_t part, const git::Lines& lines)
    {
        set(part, Place(), lines);
    }

    void MergeResultModel::toggle(std::size_t part)
    {
        Place state;
        state.taken = !places_[part].taken || places_[part].edited;
        set(part, state, state.taken ? merge_.byItself(part) : merge_.linesOf(part, git::MergeSide::Base));
    }

    void MergeResultModel::set(std::size_t part, Place state, const git::Lines& lines)
    {
        const std::size_t from = firstOffset(part);
        const std::size_t to = endOffset(part);
        const std::u16string text = (isConflict(part) ? u"\n" : u"") + textOf(lines);
        const auto shift = static_cast<std::ptrdiff_t>(text.size()) - static_cast<std::ptrdiff_t>(to - from);
        own_ = true;
        HistoryTextModel::beginGroup();
        HistoryTextModel::replace(TextRange(from, to - from), text);
        HistoryTextModel::endGroup();
        own_ = false;
        state.start = places_[part].start;
        places_[part] = std::move(state);
        for (std::size_t i = part + 1; i < places_.size(); ++i)
        {
            places_[i].start = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(places_[i].start) + shift);
        }
        judge(part);
        record();
    }

    void MergeResultModel::judge(std::size_t part)
    {
        Place& place = places_[part];
        if (isConflict(part) && !place.settled)
        {
            return;
        }
        const git::Lines lines = linesOf(part);
        const git::Lines meant = isConflict(part) ? merge_.picked(part, place.picks)
                                 : place.taken    ? merge_.byItself(part)
                                                  : merge_.linesOf(part, git::MergeSide::Base);
        place.edited = lines != meant;
        place.marked = isConflict(part) && place.edited && git::hasMarkers(lines);
    }

    bool MergeResultModel::allowed(std::size_t start, std::size_t removed, const std::u16string& inserted)
    {
        for (std::size_t i = 0; i < places_.size(); ++i)
        {
            if (!isConflict(i))
            {
                continue;
            }
            const std::size_t head = firstOffset(i);
            const bool typedOn = removed == 0 && start == head && !inserted.empty();
            bool joinsIt = false;
            if (removed > 0 && start + removed == head)
            {
                joinsIt = inserted.empty() ? start > 0 && storage().at(start - 1) != u'\n' : inserted.back() != u'\n';
            }
            if (typedOn || joinsIt || (start <= head && head < start + removed))
            {
                onRefused(*this, typedOn && !places_[i].settled ? "Take a side or some lines first; then type in them"
                                                                : "The row above a conflict can't be edited: Undo or Start Over takes the conflict back");
                return false;
            }
        }
        return true;
    }

    void MergeResultModel::moved(std::size_t start, std::size_t removed, std::size_t inserted)
    {
        for (Place& place : places_)
        {
            if (place.start > start)
            {
                place.start = place.start >= start + removed ? place.start + inserted - removed : start + inserted;
            }
        }
        for (std::size_t i = 0; i < places_.size(); ++i)
        {
            if (places_[i].start <= start + inserted && endOffset(i) >= start)
            {
                judge(i);
            }
        }
        record();
    }

    void MergeResultModel::record()
    {
        if (groups_ == 0)
        {
            states_.resize(undoStepCount());
            states_.push_back(places_);
        }
        onPlacesChanged(*this);
    }

    void MergeResultModel::setText(const std::u16string& text)
    {
        replace(TextRange(0, length()), text);
    }

    void MergeResultModel::insert(std::size_t offset, const std::u16string& text)
    {
        const std::size_t at = offset < length() ? offset : length();
        const std::size_t before = length();
        if (!allowed(at, 0, text))
        {
            return;
        }
        HistoryTextModel::insert(at, text);
        if (length() != before)
        {
            moved(at, 0, text.size());
        }
    }

    void MergeResultModel::remove(const TextRange& range)
    {
        const std::size_t before = length();
        const std::size_t start = range.start() < before ? range.start() : before;
        const std::size_t end = range.end() < before ? range.end() : before;
        if (!allowed(start, end - start, {}))
        {
            return;
        }
        HistoryTextModel::remove(range);
        if (length() != before)
        {
            moved(start, end - start, 0);
        }
    }

    void MergeResultModel::replace(const TextRange& range, const std::u16string& replacement)
    {
        if (own_)
        {
            throw std::runtime_error("MergeResultModel::replace: an edit inside of another");
        }
        const newui::text::PieceTree before = snapshot();
        const std::size_t start = range.start() < before.length() ? range.start() : before.length();
        const std::size_t end = range.end() < before.length() ? range.end() : before.length();
        if (!allowed(start, end - start, replacement))
        {
            return;
        }
        HistoryTextModel::replace(range, replacement);
        if (!snapshot().sameAs(before))
        {
            moved(start, end - start, replacement.size());
        }
    }

    void MergeResultModel::clear()
    {
        remove(TextRange(0, length()));
    }

    bool MergeResultModel::undo(TextRange* affected)
    {
        if (!HistoryTextModel::undo(affected))
        {
            return false;
        }
        places_ = states_.at(undoStepCount());
        onPlacesChanged(*this);
        return true;
    }

    bool MergeResultModel::redo(TextRange* affected)
    {
        if (!HistoryTextModel::redo(affected))
        {
            return false;
        }
        places_ = states_.at(undoStepCount());
        onPlacesChanged(*this);
        return true;
    }

    void MergeResultModel::beginGroup()
    {
        ++groups_;
        HistoryTextModel::beginGroup();
    }

    void MergeResultModel::endGroup()
    {
        const std::size_t before = undoStepCount();
        HistoryTextModel::endGroup();
        groups_ -= groups_ > 0 ? 1 : 0;
        if (groups_ == 0 && undoStepCount() != before)
        {
            record();
        }
    }
}
