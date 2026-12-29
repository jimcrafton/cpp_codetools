#pragma once

#include "../IdeContext.h"
#include "HistoryView.h"
#include "RepositoryController.h"

#include <newui/controllers.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace codetools
{
    class BranchController;
    class GitController;
    class GitDiffController;
    class QuickPickController;

    // The History tab: reads the commits, keeps them up to date while it is open, and does what it asks for. Nothing in it changes
    // the repository but creating a branch, which is BranchController's. Base: newui::Controller. Owner: the root view (createOwned).
    class HistoryController : public newui::Controller
    {
    public:
        HistoryController();

        newui::Delegate<HistoryController, bool> onFoldChosen;   // for the tabs opened from now on

        void bind(IdeContext& context, GitController& git, GitDiffController& diffs, BranchController& branches, QuickPickController& quickPick);
        void shutdown();

        // Opens the tab, or shows it again. `branch`: only its commits not faded; empty: as it was.
        void show(const std::string& branch = {});

    protected:
        void beforeDestruction() override;

    private:
        HistoryView* view() const;   // the open tab's
        std::wstring tabPath() const;
        void refresh();
        void startOver();   // what is being read is not wanted
        void readFiles();
        void act(HistoryView& view, HistoryView::Action action, const newui::Point& at);
        void showMenu(HistoryView& view, const newui::Point& at);
        void compare(const git::Commit& commit);

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        GitDiffController* diffs_ = nullptr;
        BranchController* branches_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        HistoryModel* model_ = nullptr;   // owned (createOwned)
        ComparePicker picker_;
        std::string stamp_;               // what was read last: git::historyStamp()
        std::string wantedBranch_;        // to show once it is read
        bool reading_ = false;
        bool again_ = false;              // asked for while reading
        std::uint64_t readings_ = 0;      // which tab or repository the reading is for
        std::shared_ptr<std::atomic<std::uint64_t>> filesWanted_ = std::make_shared<std::atomic<std::uint64_t>>(0);   // older ones aren't read
    };
}
