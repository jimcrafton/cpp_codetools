#pragma once

#include "../IdeContext.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

namespace codetools
{
    class BuildController;

    // Commands by id, the build's problems and the Output panel for MCP and Python.
    class ShellHostsController : public newui::Controller,
                                 public scripting::CommandHost,
                                 public scripting::ProblemHost,
                                 public scripting::OutputHost
    {
    public:
        explicit ShellHostsController(BuildController& build) : build_(build) {}
        void bind(IdeContext& context) { context_ = &context; }

        std::vector<scripting::CommandInfo> commands() override;
        std::optional<scripting::CommandInfo> findCommand(const std::string& id) override;
        void runCommand(const std::string& id) override;
        std::vector<scripting::Problem> problems(std::size_t max, bool notes) override;
        std::string output(std::size_t maxChars) override;

    private:
        IdeContext* context_ = nullptr;
        BuildController& build_;
    };
}
