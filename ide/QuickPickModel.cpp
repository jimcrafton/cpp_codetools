#include "QuickPickModel.h"

#include <algorithm>
#include <iterator>

namespace codetools
{
    void QuickPickModel::reset(const std::string& placeholder)
    {
        placeholder_ = placeholder;
        note_.clear();
        busy_ = false;
        query_.clear();
        items_.clear();
        fitting_.clear();
        rows_.clear();
        selected_.reset();
        touched_ = false;
        onChanged(*this);
    }

    void QuickPickModel::match(const std::vector<std::size_t>* among, std::size_t first)
    {
        const FuzzyMatcher matcher(query_);
        FuzzyMatcher::Match found;
        const auto look = [&](std::size_t at) {
            if (matcher.match(items_[at].text, items_[at].nameAt, found))
            {
                fitting_.push_back(Fit{ at, found.score });
            }
        };
        if (among != nullptr)
        {
            for (const std::size_t at : *among)
            {
                look(at);
            }
            return;
        }
        for (std::size_t at = first; at < items_.size(); ++at)
        {
            look(at);
        }
    }

    void QuickPickModel::rank()
    {
        const auto better = [this](const Fit& a, const Fit& b) {
            if (a.score != b.score)
            {
                return a.score > b.score;
            }
            const std::string& textA = items_[a.item].text;
            const std::string& textB = items_[b.item].text;
            if (!query_.empty() && textA.size() != textB.size())
            {
                return textA.size() < textB.size();
            }
            return a.item < b.item;
        };
        const std::size_t shown = fitting_.size() < kMaxRows ? fitting_.size() : kMaxRows;
        std::vector<Fit> best(shown);
        std::partial_sort_copy(fitting_.begin(), fitting_.end(), best.begin(), best.end(), better);
        const FuzzyMatcher matcher(query_);
        rows_.clear();
        for (const Fit& fit : best)
        {
            FuzzyMatcher::Match found;
            matcher.match(items_[fit.item].text, items_[fit.item].nameAt, found);
            rows_.push_back(Row{ fit.item, fit.score, std::move(found.marks) });
        }
    }

    void QuickPickModel::selectItem(std::optional<std::size_t> item)
    {
        selected_ = rows_.empty() ? std::optional<std::size_t>() : std::optional<std::size_t>(0);
        for (std::size_t i = 0; item && i < rows_.size(); ++i)
        {
            if (rows_[i].item == *item)
            {
                selected_ = i;
            }
        }
    }

    void QuickPickModel::add(std::vector<QuickPickItem> items)
    {
        if (items.empty())
        {
            return;
        }
        const std::optional<std::size_t> kept = selected_ ? std::optional<std::size_t>(rows_[*selected_].item) : std::nullopt;
        const std::size_t first = items_.size();
        items_.insert(items_.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
        match(nullptr, first);
        rank();
        const auto isKept = [&kept](const Row& row) { return row.item == *kept; };
        if (kept && std::none_of(rows_.begin(), rows_.end(), isKept))
        {
            // Better ones pushed it off the end: it stays as the last.
            FuzzyMatcher::Match found;
            FuzzyMatcher(query_).match(items_[*kept].text, items_[*kept].nameAt, found);
            rows_.back() = Row{ *kept, found.score, std::move(found.marks) };
        }
        selectItem(kept);
        onChanged(*this);
    }

    void QuickPickModel::setNote(const std::string& note)
    {
        if (note_ != note)
        {
            note_ = note;
            onChanged(*this);
        }
    }

    void QuickPickModel::setBusy(bool busy)
    {
        if (busy_ != busy)
        {
            busy_ = busy;
            onChanged(*this);
        }
    }

    void QuickPickModel::setQuery(const std::string& query)
    {
        if (query_ == query)
        {
            return;
        }
        touched_ = true;
        // Typed on: only what fitted before can fit.
        const bool longer = !query_.empty() && query.compare(0, query_.size(), query_) == 0;
        std::vector<std::size_t> before;
        if (longer)
        {
            for (const Fit& fit : fitting_)
            {
                before.push_back(fit.item);
            }
        }
        query_ = query;
        fitting_.clear();
        match(longer ? &before : nullptr, 0);
        rank();
        selectItem(std::nullopt);
        onChanged(*this);
    }

    void QuickPickModel::select(std::size_t row)
    {
        if (row < rows_.size() && (selected_ != row || !touched_))
        {
            selected_ = row;
            touched_ = true;
            onChanged(*this);
        }
    }

    void QuickPickModel::moveSelection(long rows)
    {
        if (rows_.empty())
        {
            return;
        }
        const long last = static_cast<long>(rows_.size()) - 1;
        const long now = selected_ ? static_cast<long>(*selected_) : 0;
        long next = now + rows;
        if (rows == 1 || rows == -1)
        {
            next = next < 0 ? last : next > last ? 0 : next;
        }
        next = next < 0 ? 0 : next > last ? last : next;
        select(static_cast<std::size_t>(next));
    }

    std::string QuickPickModel::footer() const
    {
        std::string out = note_;
        const auto add = [&out](const std::string& text) { out += (out.empty() ? "" : "   ") + text; };
        if (rows_.size() < fitting_.size())
        {
            add("more... (" + std::to_string(fitting_.size()) + " fit, the best " + std::to_string(rows_.size()) + " shown)");
        }
        else if (rows_.empty() && !busy_ && (!items_.empty() || note_.empty()))
        {
            add(items_.empty() ? "Nothing to show" : "Nothing fits");
        }
        return out.empty() && busy_ ? "Looking..." : out;
    }
}
