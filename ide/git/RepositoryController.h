#pragma once

#include "../IdeContext.h"
#include "../QuickPickController.h"
#include "RepositoryModel.h"

#include <git/repository.h>

#include <newui/controllers.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace codetools
{
    struct GitAction;
    class BranchController;
    class ChangesController;
    class GitController;
    class GitDiffController;
    class GitPanel;
    class HistoryController;
    class SshKeyController;

    // The files two commits differ in, in a quick pick: picking one shows its diff. Plain: RepositoryController's own member.
    class ComparePicker : public QuickPickProvider
    {
    public:
        explicit ComparePicker(GitDiffController*& diffs) : diffs_(diffs) {}
        void set(const std::string& title, std::vector<git::ComparedFile> files);
        std::string placeholder() const override { return title_; }
        void start(QuickPickModel& model) override;
        void picked(const QuickPickItem& item) override;

    private:
        GitDiffController*& diffs_;
        std::string title_;
        std::vector<git::ComparedFile> files_;
    };

    // The Repository view of the Changes panel: reads what it shows, and does what its rows' menus say. All of it is the
    // user's, never MCP's. Base: newui::Controller. Owner: the root view (createOwned).
    class RepositoryController : public newui::Controller
    {
    public:
        RepositoryController();

        // Before ChangesController::bind(), whose panel shows it.
        RepositoryModel& model();
        void bind(IdeContext& context, GitController& git, GitDiffController& diffs, HistoryController& history, BranchController& branches, ChangesController& changes,
                  QuickPickController& quickPick, SshKeyController& sshKeys);
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        struct MenuEntry
        {
            std::string label;             // empty: a line
            std::function<void()> run;     // empty: greyed
        };

        void addCommands();
        // Reads the repository, if the view is shown.
        void refresh();
        void add(RepositoryRow::Kind kind);
        void open(const RepositoryRow& row);
        void showMenu(const RepositoryRow& row, const newui::Point& at);
        std::vector<MenuEntry> menuOf(const RepositoryRow& row);
        std::vector<MenuEntry> branchMenu(const RepositoryRow& row);
        std::vector<MenuEntry> remoteMenu(const RepositoryRow& row);

        void merge(const std::string& branch);
        void giveUpMerge();
        void deleteMerged();
        void renameBranch(const std::string& branch);
        void pushBranch(const git::Branch& branch);
        void compareWithCurrent(const std::string& branch);
        void showStash(const RepositoryRow& row);
        void addRemote();
        void changeAddress(const git::Remote& remote);
        void stash();
        // `then` gets stash@{n} as the list is now: others may have come or gone.
        void withStash(const std::string& commit, std::function<void(const std::string& name)> then);
        void applyStash(const RepositoryRow& row, bool drop);
        void createTag();
        void pushTag(const std::string& tag);
        void addWorktree();
        void openWorktree(const std::string& folder, bool inIde);
        void changeIdentity();
        void useGlobalIdentity();

        void compared(const std::string& title, const git::Comparison& comparison);
        // A name for something, asked for. False: cancelled, or it isn't one.
        bool askName(const std::string& title, const std::string& message, std::string& name) const;
        bool confirm(const std::string& question, const std::string& title) const;
        // Files are about to change under the tabs with unsaved text: go on?
        bool settled(const std::string& what) const;
        void run(const std::string& name, std::vector<std::string> args);
        const git::Remote* remoteNamed(const std::string& name) const;

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        GitDiffController* diffs_ = nullptr;
        HistoryController* history_ = nullptr;
        BranchController* branches_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        SshKeyController* sshKeys_ = nullptr;
        RepositoryModel* model_ = nullptr;   // owned (createOwned)
        GitPanel* panel_ = nullptr;          // the dock's; null once it is gone
        static constexpr std::size_t kNamesShown = 15;   // in a question
        ComparePicker picker_;
        std::uint64_t question_ = 0;         // an answer to an older one is dropped
    };
}
