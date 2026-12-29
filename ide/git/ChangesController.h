#pragma once

#include "../IdeContext.h"
#include "ChangesPanel.h"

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
        void bind(IdeContext& context, GitController& git, GitDiffController& diffs, ExplorerController& explorer, ClaudeController& claude);
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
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
        ChangesPanel* panel_ = nullptr;   // the dock's; null once it is gone
        bool writing_ = false;            // Claude's next answer is the message
        std::string amended_;             // the message put in the box for the amend
    };
}
