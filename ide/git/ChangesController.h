#pragma once

#include "../IdeContext.h"
#include "GitPanel.h"

#include <newui/controllers.h>

#include <string>

namespace codetools
{
    class ClaudeController;
    class ExplorerController;
    class GitController;
    class GitDiffController;

    // The Changes panel (staging, discarding, committing), a message written by Claude, and git's entries in the explorer's
    // menus. Base: newui::Controller. Owner: the root view (createOwned).
    class ChangesController : public newui::Controller
    {
    public:
        static constexpr const char* kPanel = "changes";   // the dock's

        newui::Delegate<ChangesController, const std::string&> onHistory;   // of a file (its path in the repository), from a menu

        newui::Delegate<ChangesController> onGiveUpMerge;
        newui::Delegate<ChangesController, const std::string&> onOpenConflicts;   // of a file, in its text
        newui::Delegate<ChangesController, const std::string&> onOpenMerge;       // of a file, in the merge editor

        void bind(IdeContext& context, GitController& git, GitDiffController& diffs, ExplorerController& explorer, ClaudeController& claude,
                  RepositoryModel& repository);
        // The dock panel's body, after bind().
        GitPanel& panel() const { return *body_; }
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void show();   // the panel, at the changes
        void act(ChangesPanel::Action action);
        void showMenu(const ChangeRow& row);
        void commit(bool all);
        void loadAmended();
        void writeMessage();
        void messageWritten(const std::string& answer);
        void bindExplorer(ExplorerController& explorer);

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        GitDiffController* diffs_ = nullptr;
        ClaudeController* claude_ = nullptr;
        GitPanel* body_ = nullptr;        // the dock's; null once it is gone
        ChangesPanel* panel_ = nullptr;   // in it; the same
        bool writing_ = false;            // Claude's next answer is the message
        std::string amended_;             // the message put in the box for the amend
    };
}
