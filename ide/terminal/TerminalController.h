#pragma once

#include "../IdeContext.h"
#include "CommandRun.h"
#include "TerminalProfiles.h"

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/geometry.h>

#include <cstddef>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace codetools
{
    class BuildController;
    class ExplorerController;
    class TerminalModel;
    class TerminalPanel;
    class TerminalView;
    struct TerminalLink;

    // The Terminal panel (docs/feature-roadmap.md, feature 38): tabs, each with a shell of a profile, started in the open
    // folder when the user asks for it. Closing a tab ends its shell, closing the panel all of them. Only the user starts
    // one. MCP has a tab of its own, "Claude", for the commands the user allows it (CommandRun).
    class TerminalController : public newui::Controller
    {
    public:
        // Adds the panel and view.terminal. Before the docks are built.
        void bind(IdeContext& context, ExplorerController& explorer, BuildController& build);
        // Runs a command in the Claude tab, made when there is none (options.size is the tab's), and brings that to the front
        // without the keyboard; it stays behind while the user is in another terminal. Returns the run's id, or throws HostError.
        unsigned long long runCommand(CommandRun::Request request);
        CommandRun& commandRun() { return *run_; }
        // A tab of its own for the user, with the keyboard.
        void open(const TerminalProfile& profile);
        // Asked when the + menu opens: what else to offer, after the setting's profiles.
        newui::Delegate<TerminalController, std::vector<TerminalProfile>& /*more*/> onMoreProfiles;
        // Ends the shells and everything they started (the window is closing).
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        // What a worker thread checks before it posts back.
        struct Alive
        {
            std::mutex mutex;
            bool value = true;
        };

        static std::vector<TerminalProfile> profiles();   // as the setting has them now

        void show();
        bool userIsInTerminal() const;   // the keyboard is in the panel
        void connectView(TerminalView& view);
        void openTab(const TerminalProfile& profile);
        void closeTab(std::size_t index);
        void closeAll();             // the panel was put away: one untouched tab is left
        void chooseProfile(const newui::Point& screen);
        void startShell(TerminalView& view);
        void launch(TerminalView& view, const build::Environment& env);
        void startInDevEnvironment(TerminalView& view);
        // A file the output names, if it is under the open folder; empty otherwise.
        std::string findFile(const std::string& path, const std::string& directory) const;
        void open(const TerminalLink& link);

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        BuildController* build_ = nullptr;
        TerminalPanel* panel_ = nullptr;      // owned by the dock panel's view tree; null once that is gone
        CommandRun* run_ = nullptr;           // createOwned
        TerminalView* untouched_ = nullptr;   // the tab that has not been used: it takes whatever profile is wanted next
        TerminalView* claude_ = nullptr;      // the Claude tab's, while there is one: no shell of the user's runs in it
        std::set<TerminalView*> preparing_;   // waiting for the Visual Studio environment; only compared, never followed
        std::shared_ptr<Alive> alive_ = std::make_shared<Alive>();
    };
}
