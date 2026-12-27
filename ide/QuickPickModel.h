#pragma once

#include "FuzzyMatcher.h"

#include <newui/models.h>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace codetools
{
    // One thing a quick pick offers.
    struct QuickPickItem
    {
        std::string text;            // what is matched and shown: "Shape::area", "ide/main.cpp"
        std::size_t nameAt = 0;      // where its own name starts in it; what is before is shown muted
        std::string detail;          // on the right: "shape.cpp:12"
        std::string kind;            // its icon: a symbol's kind (CompletionList::iconFor), or "file"
        std::string file;            // where it goes
        std::size_t line = 0;        // 1-based; 0: just the file
        std::size_t column = 0;
        std::string id;              // for a provider whose items aren't places
    };

    // What a quick pick shows: the items there are so far, what was typed, the ones that fit best first, and the selection.
    // Items may be added at any time: the selected one stays selected. onChanged: any of these. UI thread only.
    // Base: newui::Model. Owner: QuickPickController (createOwned).
    class QuickPickModel : public newui::Model
    {
    public:
        static constexpr std::size_t kMaxRows = 300;

        struct Row
        {
            std::size_t item = 0;    // in items()
            int score = 0;
            std::vector<std::pair<std::size_t, std::size_t>> marks;   // the letters matched in its text
        };

        // Nothing typed, no items.
        void reset(const std::string& placeholder);
        const std::string& placeholder() const { return placeholder_; }

        void add(std::vector<QuickPickItem> items);
        // A line at the bottom of the list: what is still going on, or why there is nothing.
        void setNote(const std::string& note);
        void setBusy(bool busy);     // more items are on their way
        bool busy() const { return busy_; }

        const std::string& query() const { return query_; }
        // Shows what fits; the best is selected.
        void setQuery(const std::string& query);

        const std::vector<QuickPickItem>& items() const { return items_; }
        const std::vector<Row>& rows() const { return rows_; }
        const QuickPickItem* item(std::size_t row) const { return row < rows_.size() ? &items_[rows_[row].item] : nullptr; }
        std::size_t matchCount() const { return fitting_.size(); }

        std::optional<std::size_t> selected() const { return selected_; }
        const QuickPickItem* selectedItem() const { return selected_ ? item(*selected_) : nullptr; }
        void select(std::size_t row);
        // By rows, stopping at the ends; one step at a time goes around them.
        void moveSelection(long rows);
        // Whether the user typed or moved the selection: it is a choice, not just where the list started.
        bool touched() const { return touched_; }

        // The bottom line: the note, and "more..." when rows() is cut.
        std::string footer() const;

        std::size_t size() const override { return rows_.size(); }
        bool empty() const override { return rows_.empty(); }

    private:
        struct Fit
        {
            std::size_t item = 0;
            int score = 0;
        };
        // Matches items from `first` on, and adds those that fit to fitting_.
        void match(const std::vector<std::size_t>* among, std::size_t first);
        void rank();                 // rows_ from fitting_
        void selectItem(std::optional<std::size_t> item);

        std::string placeholder_;
        std::string note_;
        bool busy_ = false;
        std::string query_;
        std::vector<QuickPickItem> items_;
        std::vector<Fit> fitting_;
        std::vector<Row> rows_;
        std::optional<std::size_t> selected_;
        bool touched_ = false;
    };
}
