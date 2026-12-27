#pragma once

#include "FileSearch.h"
#include "IdeContext.h"
#include "WorkerThread.h"

#include <SymbolQueries.h>

#include <newui/controllers.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace codetools
{
    class ExplorerController;
    class FindInFilesBar;
    class ReferencesController;

    // Find in Files (Ctrl+Shift+F) and Replace in Files: the box above the References panel, and the search of the open
    // folder on a worker, its matches streaming into that panel's list.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class FindInFilesController : public newui::Controller
    {
    public:
        static constexpr std::size_t kMaxSeed = 200;   // of a selection the box starts with

        void bind(IdeContext& context, ReferencesController& references, ExplorerController& explorer);
        void shutdown();

        // The box, with the editor's selection in it.
        void show();
        // What a search of the open folder reads: the limits, what the explorer skips, the open documents' own texts.
        FileSearch::Query query(const TextMatcher::Options& what, const std::string& globs, bool forReplace) const;
        static CodeToolsVsix::SymbolUsePlace useOf(const std::string& path, const FileSearch::Match& match);

    protected:
        void beforeDestruction() override;

    private:
        void find();
        void replace(bool preview);
        // False when nothing was running.
        bool cancel();
        void escape();
        void hide();
        void replaced(CodeToolsVsix::SymbolRename change, const FileSearch::Progress& progress, bool preview);
        // The text as it can be searched for; false: said why not.
        bool asked(TextMatcher::Options& what, TextMatcher& matcher);
        static std::string scopeOf(const FileSearch::Progress& progress, std::uint64_t maxBytes);

        IdeContext* context_ = nullptr;
        ReferencesController* references_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        FindInFilesBar* bar_ = nullptr;                   // the dock panel's; null once it is gone
        std::shared_ptr<std::atomic<bool>> running_;      // the search under way: true ends it; null: none
        WorkerThread worker_;
    };
}
