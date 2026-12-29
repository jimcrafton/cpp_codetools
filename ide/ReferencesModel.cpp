#include "ReferencesModel.h"

#include <map>
#include <stdexcept>

namespace codetools
{
    using CodeToolsVsix::SymbolUsePlace;
    using CodeToolsVsix::UseKind;

    std::uint64_t ReferencesModel::add(Search search)
    {
        search.id = ++lastId_;
        busy_.clear();
        for (auto it = searches_.begin(); it != searches_.end();)
        {
            it = it->pinned ? std::next(it) : searches_.erase(it);
        }
        if (searches_.size() >= kMaxSearches)
        {
            searches_.erase(searches_.begin());
        }
        searches_.push_back(std::move(search));
        shown_ = searches_.size() - 1;
        filter_.reset();
        refresh();
        onChanged(*this);
        return lastId_;
    }

    ReferencesModel::Search* ReferencesModel::find(std::uint64_t id)
    {
        for (Search& search : searches_)
        {
            if (search.id == id)
            {
                return &search;
            }
        }
        return nullptr;
    }

    void ReferencesModel::append(std::uint64_t id, std::vector<SymbolUsePlace> uses, const std::string& scope)
    {
        Search* search = find(id);
        if (search == nullptr)
        {
            return;
        }
        search->scope = scope;
        for (SymbolUsePlace& use : uses)
        {
            if (search == shown() && (!filter_ || use.kind == *filter_))
            {
                visible_.push_back(search->found.uses.size());
            }
            search->found.uses.push_back(std::move(use));
        }
        onChanged(*this);
    }

    void ReferencesModel::finish(std::uint64_t id, const std::string& scope)
    {
        if (Search* search = find(id))
        {
            search->running = false;
            search->scope = scope;
            onChanged(*this);
        }
    }

    void ReferencesModel::setBusy(const std::string& text)
    {
        if (busy_ != text)
        {
            busy_ = text;
            onChanged(*this);
        }
    }

    void ReferencesModel::show(std::size_t index)
    {
        if (index >= searches_.size())
        {
            throw std::runtime_error("ReferencesModel::show: no such search");
        }
        if (index != shown_)
        {
            shown_ = index;
            filter_.reset();
            refresh();
            onChanged(*this);
        }
    }

    void ReferencesModel::setPinned(bool pinned)
    {
        if (shown_ < searches_.size() && searches_[shown_].pinned != pinned)
        {
            searches_[shown_].pinned = pinned;
            onChanged(*this);
        }
    }

    void ReferencesModel::removeShown()
    {
        if (shown_ >= searches_.size())
        {
            return;
        }
        searches_.erase(searches_.begin() + static_cast<std::ptrdiff_t>(shown_));
        shown_ = searches_.empty() ? 0 : searches_.size() - 1;
        filter_.reset();
        refresh();
        onChanged(*this);
    }

    std::vector<std::pair<UseKind, std::size_t>> ReferencesModel::kinds() const
    {
        std::map<UseKind, std::size_t> counts;
        if (const Search* search = shown())
        {
            for (const SymbolUsePlace& use : search->found.uses)
            {
                ++counts[use.kind];
            }
        }
        return { counts.begin(), counts.end() };
    }

    void ReferencesModel::setFilter(std::optional<UseKind> kind)
    {
        if (filter_ != kind)
        {
            filter_ = kind;
            refresh();
            onChanged(*this);
        }
    }

    void ReferencesModel::refresh()
    {
        visible_.clear();
        current_.reset();
        const Search* search = shown();
        for (std::size_t i = 0; search != nullptr && i < search->found.uses.size(); ++i)
        {
            if (!filter_ || search->found.uses[i].kind == *filter_)
            {
                visible_.push_back(i);
            }
        }
    }

    const SymbolUsePlace* ReferencesModel::use(std::size_t position) const
    {
        return position < visible_.size() ? &shown()->found.uses[visible_[position]] : nullptr;
    }

    void ReferencesModel::setCurrent(std::size_t position)
    {
        if (position < visible_.size() && current_ != position)
        {
            current_ = position;
            onChanged(*this);
        }
    }

    const SymbolUsePlace* ReferencesModel::step(int direction)
    {
        if (visible_.empty())
        {
            return nullptr;
        }
        const std::size_t count = visible_.size();
        const std::size_t next = !current_ ? (direction > 0 ? 0 : count - 1) : (*current_ + (direction > 0 ? 1 : count - 1)) % count;
        setCurrent(next);
        return use(next);
    }

    std::string ReferencesModel::summary() const
    {
        if (!busy_.empty())
        {
            return busy_;
        }
        const Search* search = shown();
        if (search == nullptr)
        {
            return "Find All References (Shift+F12) lists the uses of the name at the caret here";
        }
        const std::size_t uses = visible_.size();
        const std::size_t files = search->found.fileCount();
        std::string text = std::to_string(uses);
        if (filter_)
        {
            text += " of " + std::to_string(search->found.uses.size());
        }
        if (search->ofText)
        {
            text += uses == 1 ? " match of " : " matches of ";
        }
        else
        {
            text += search->rename ? (uses == 1 ? " change: " : " changes: ") : (uses == 1 ? " use of " : " uses of ");
        }
        text += search->found.name + " in " + std::to_string(files) + (files == 1 ? " file" : " files");
        if (!search->scope.empty())
        {
            text += (search->running ? " so far. " : ". ") + search->scope;
        }
        if (!search->found.notSearched.empty())
        {
            text += search->rename ? ". Left as it is: " : ". Not searched: ";
            for (std::size_t i = 0; i < search->found.notSearched.size(); ++i)
            {
                text += (i == 0 ? "" : ", ") + search->found.notSearched[i];
            }
        }
        return text;
    }
}
