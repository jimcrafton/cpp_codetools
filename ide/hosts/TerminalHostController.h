#pragma once

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <build/devenv.h>

#include <memory>
#include <string>

namespace codetools
{
    class BuildController;
    class ExplorerController;
    class TerminalController;

    // MCP's commands (terminal_run): what one would run, and running it in the Terminal panel's Claude tab. Whether it may is
    // McpController's to ask.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class TerminalHostController : public newui::Controller, public scripting::TerminalHost
    {
    public:
        TerminalHostController(TerminalController& terminal, ExplorerController& explorer, BuildController& build);

        void prepareProfile(const std::string& profile) override;
        scripting::TerminalPlan planCommand(const std::string& command, const std::string& profile) override;
        unsigned long long startCommand(const scripting::TerminalPlan& plan) override;
        std::optional<scripting::TerminalRun> commandRun(unsigned long long id) override;
        std::string commandOutput(unsigned long long id, bool& cut) override;
        void cancelCommand(unsigned long long id) override;

    private:
        // The user's folder, which must be on this computer.
        std::string localFolder() const;

        TerminalController& terminal_;
        ExplorerController& explorer_;
        BuildController& build_;
        const std::shared_ptr<build::DevEnvironmentSource> devEnvironment_;   // thread-safe
    };
}
