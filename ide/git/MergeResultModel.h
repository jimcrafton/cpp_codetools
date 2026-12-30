#pragma once

#include <git/merge.h>

#include <newui/delegate.h>
#include <newui/texthistory.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    // The result of a merge while it is made: a text to edit that knows which of its lines stand for which part of the merge. Above
    // the lines of a conflict is an empty one for its head, which can't be edited and isn't saved. What was taken goes back with
    // Undo. Base: newui::text::HistoryTextModel. Owner: the text control it is set in.
    class MergeResultModel : public newui::text::HistoryTextModel
    {
    public:
        struct Place
        {
            std::size_t start = 0;   // of its lines; a conflict's head is the line before
            bool settled = true;
            bool taken = true;
            bool edited = false;     // by hand
            bool marked = false;     // it has conflict markers in it
            std::vector<git::MergePick> picks;
            bool sameState(const Place& other) const
            {
                return settled == other.settled && taken == other.taken && edited == other.edited && marked == other.marked && picks == other.picks;
            }
        };

        void load(git::Merge merge);
        const git::Merge& merge() const { return merge_; }
        const std::vector<Place>& places() const { return places_; }
        bool isConflict(std::size_t part) const { return merge_.parts[part].kind == git::MergePart::Kind::Conflict; }
        bool isOpen(std::size_t part) const { return isConflict(part) && (!places_[part].settled || places_[part].marked); }
        std::size_t openCount() const;
        std::size_t firstOffset(std::size_t part) const { return places_[part].start - (isConflict(part) ? 1 : 0); }   // with the head
        std::size_t endOffset(std::size_t part) const;
        std::size_t partAt(std::size_t offset) const;   // the last one that starts there or before
        git::Lines linesOf(std::size_t part) const;

        // All of a side's lines, or none when all are in. One line, or not. Not when the part was edited by hand.
        void takeSide(std::size_t part, git::MergeSide side);
        void takeLine(std::size_t part, git::MergePick pick);
        void swapSides(std::size_t part);
        void leaveEmpty(std::size_t part);
        void startOver(std::size_t part);
        void put(std::size_t part, const git::Lines& lines);   // as if typed
        void toggle(std::size_t part);                         // a change of one side: in, or out

        // The text without the heads.
        std::wstring shownText() const;
        // As a file with "\n": conflicts that are open have their markers.
        std::wstring savedText(const std::wstring& mineLabel, const std::wstring& theirsLabel) const;

        void setText(const std::u16string& text) override;
        void insert(std::size_t offset, const std::u16string& text) override;
        void remove(const newui::text::TextRange& range) override;
        void replace(const newui::text::TextRange& range, const std::u16string& replacement) override;
        void clear() override;
        bool undo(newui::text::TextRange* affected = nullptr) override;
        bool redo(newui::text::TextRange* affected = nullptr) override;
        void beginGroup() override;
        void endGroup() override;

        // After an edit, once places() is right again.
        newui::Delegate<MergeResultModel> onPlacesChanged;
        // An edit that can't be made; why, for the user.
        newui::Delegate<MergeResultModel, const std::string&> onRefused;

    private:
        static constexpr std::size_t kMostSteps = 1000000;   // states_ has one for each

        bool allowed(std::size_t start, std::size_t removed, const std::u16string& inserted);
        void moved(std::size_t start, std::size_t removed, std::size_t inserted);
        void judge(std::size_t part);   // edited, marked
        void set(std::size_t part, Place state, const git::Lines& lines);
        bool untyped(std::size_t part);
        void record();

        git::Merge merge_;
        std::vector<Place> places_;                  // a part each
        std::vector<std::vector<Place>> states_;     // by the number of steps that can be undone
        std::size_t groups_ = 0;
        bool own_ = false;                           // set()'s edit
    };
}
