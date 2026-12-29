#pragma once

#include "../IdeContext.h"
#include "HistoryView.h"
#include "RepositoryController.h"

#include <newui/controllers.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace codetools
{
    class BranchController;
    class GitController;
    class GitDiffController;
    class QuickPickController;

    // The History tabs, the repository's and files': reads the commits, keeps them up to date while they are open, and does what they ask for. Nothing in them changes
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
        // The commits that changed a file (its path in the repository), in a tab of its own.
        void showFile(const std::string& relative);

    protected:
        void beforeDestruction() override;

    private:
        // An open tab: the repository's history, or a file's.
        struct Tab
        {
            std::uint64_t id = 0;
            HistoryModel* model = nullptr;   // owned (createOwned), freed after its view
            std::string stamp;               // what was read last: git::historyStamp(), or git::headOf() for a file
            std::string wantedBranch;        // to show once it is read
            std::string wantedCommit;
            bool reading = false;
            bool again = false;              // asked for while reading
            std::shared_ptr<std::atomic<std::uint64_t>> filesWanted = std::make_shared<std::atomic<std::uint64_t>>(0);   // older ones aren't read
        };

        // `file`: empty for the repository's. The tab's place is by id: tabs come and go while something is read.
        Tab& openTab(const std::string& file);
        Tab* tabOf(std::uint64_t id);
        Tab* tabOf(const HistoryView& view);
        HistoryView* viewOf(const Tab& tab) const;
        std::wstring tabPath(const std::string& file) const;
        void forgetClosed();
        void refresh(Tab& tab);
        void readFiles(Tab& tab);
        void act(HistoryView& view, HistoryView::Action action, const newui::Point& at);
        void showMenu(HistoryView& view, const std::vector<std::pair<std::string, HistoryView::Action>>& entries, const newui::Point& at);
        void compare(const HistoryModel& model);
        void compareFile(const HistoryModel& model);

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        GitDiffController* diffs_ = nullptr;
        BranchController* branches_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        ComparePicker picker_;
        std::vector<std::unique_ptr<Tab>> tabs_;
        std::uint64_t lastId_ = 0;
        bool closing_ = false;
    };
}
