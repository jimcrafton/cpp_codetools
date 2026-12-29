#pragma once

#include <SymbolQueries.h>

#include <newui/models.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // What the References panel shows: the searches kept, the one shown, its kind filter and the use stepped to. A new
    // search replaces the one that isn't pinned. onChanged: any of these. UI thread only.
    // Base: newui::Model. Owner: ReferencesController (createOwned).
    class ReferencesModel : public newui::Model
    {
    public:
        static constexpr std::size_t kMaxSearches = 10;   // pinned ones kept; the oldest goes first

        struct Search
        {
            CodeToolsVsix::SymbolReferences found;
            std::optional<CodeToolsVsix::SymbolRename> rename;   // a preview: what Apply applies
            bool pinned = false;
            bool ofText = false;          // Find in Files: found.uses arrive while it runs
            bool running = false;
            std::string scope;            // what was searched: "812 files searched, 2 binary skipped"
            std::uint64_t id = 0;         // add() gives it
        };

        // Shows it, in place of the unpinned one.
        std::uint64_t add(Search search);
        // More of a search that runs, and how far it is; one that is gone is left alone. The use stepped to stays.
        void append(std::uint64_t id, std::vector<CodeToolsVsix::SymbolUsePlace> uses, const std::string& scope);
        void finish(std::uint64_t id, const std::string& scope);
        // A line about what goes on ("Searching for uses..."), until the next add().
        void setBusy(const std::string& text);
        const std::string& busy() const { return busy_; }

        const std::vector<Search>& searches() const { return searches_; }
        std::size_t shownIndex() const { return shown_; }
        const Search* shown() const { return shown_ < searches_.size() ? &searches_[shown_] : nullptr; }
        void show(std::size_t index);
        void setPinned(bool pinned);
        // Takes the shown search away (its preview was applied).
        void removeShown();

        // The kinds the shown search has, in the order useKindName() lists them, and how many uses of each.
        std::vector<std::pair<CodeToolsVsix::UseKind, std::size_t>> kinds() const;
        std::optional<CodeToolsVsix::UseKind> filter() const { return filter_; }
        void setFilter(std::optional<CodeToolsVsix::UseKind> kind);
        // Indexes into shown()->found.uses that the filter lets through.
        const std::vector<std::size_t>& visible() const { return visible_; }

        // The use stepped to or clicked (an index into visible()).
        std::optional<std::size_t> current() const { return current_; }
        void setCurrent(std::size_t position);
        // One on (+1) or back (-1), around the ends; null when there are none.
        const CodeToolsVsix::SymbolUsePlace* step(int direction);
        const CodeToolsVsix::SymbolUsePlace* use(std::size_t position) const;

        // "12 uses of area in 3 files", and what wasn't searched.
        std::string summary() const;

        std::size_t size() const override { return visible_.size(); }
        bool empty() const override { return visible_.empty(); }

    private:
        void refresh();   // visible_ from the filter
        Search* find(std::uint64_t id);

        std::vector<Search> searches_;
        std::size_t shown_ = 0;
        std::uint64_t lastId_ = 0;
        std::string busy_;
        std::optional<CodeToolsVsix::UseKind> filter_;
        std::vector<std::size_t> visible_;
        std::optional<std::size_t> current_;
    };
}
