#pragma once

#include "../IdeContext.h"
#include "../QuickPickController.h"

#include <newui/controllers.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace codetools
{
    class BranchController;
    class GitController;

    // The branches in a quick pick, for switching to one or for deleting one. Plain: BranchController's own member.
    class BranchPicker : public QuickPickProvider
    {
    public:
        BranchPicker(BranchController& owner, bool deleting) : owner_(owner), deleting_(deleting) {}
        std::string placeholder() const override { return deleting_ ? "Delete a branch" : "Switch to a branch"; }
        void start(QuickPickModel& model) override;
        void picked(const QuickPickItem& item) override;
        void ended() override { ++question_; }

    private:
        BranchController& owner_;
        bool deleting_;
        std::size_t question_ = 0;   // an answer for a picker that is gone is dropped
    };

    // Branches (switch, create, delete), fetch, pull and push: all the user's own commands, never MCP's.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class BranchController : public newui::Controller
    {
    public:
        BranchController();

        void bind(IdeContext& context, GitController& git, QuickPickController& quickPick);
        void shutdown();

        // A branch on a remote: the local one of its name, made to follow it when there is none.
        void switchToBranch(const std::string& name, bool remote);
        // Asks for the name. `start`: what git calls the place, `shown` what the user does.
        void createFrom(const std::string& start, const std::string& shown);
        void remove(const std::string& branch);

    protected:
        void beforeDestruction() override;

    private:
        friend class BranchPicker;
        struct Branch
        {
            std::string name;     // "main", "origin/main"
            bool remote = false;
            bool current = false;
            std::string detail;   // its last commit
        };
        void branches(std::function<void(std::vector<Branch>)> done);

        void pickSwitch(const std::string& id);
        void switchTo(const std::string& branch, std::vector<std::string> args);
        void create();
        void push();
        void pushNew(const std::string& remote);
        void run(const std::string& name, std::vector<std::string> args);
        bool confirm(const std::string& question, const std::string& title) const;

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        BranchPicker switcher_;
        BranchPicker deleter_;
    };
}
