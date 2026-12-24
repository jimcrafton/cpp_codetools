#pragma once

#include "../IdeContext.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <memory>

namespace cmakemodel
{
    struct Model;
}

namespace codetools
{
    class BuildController;

    // Configure and build, and edits of the project's CMake files, for MCP and Python. Reads go to the build::BuildSession,
    // which is thread-safe.
    class BuildHostController : public newui::Controller, public scripting::BuildHost, public scripting::CMakeHost
    {
    public:
        explicit BuildHostController(BuildController& build) : build_(build) {}
        void bind(IdeContext& context) { context_ = &context; }

        scripting::BuildState buildState() override;
        scripting::BuildSetup buildSetup() override;
        scripting::BuildLines buildOutput(std::size_t maxLines) override;
        bool waitForBuild(long long seconds) override;
        void cancelBuild() override;
        void selectBuild(const std::string& preset, const std::string& target) override;
        void startBuild(const std::string& action, const std::string& preset, const std::string& target) override;

        std::string cmakeTarget(const std::string& name) override;
        scripting::CMakeEditResult editCMake(const scripting::CMakeEdit& edit, bool dryRun) override;

    private:
        // The selected preset's File API model. Throws HostError.
        std::shared_ptr<const cmakemodel::Model> model() const;

        IdeContext* context_ = nullptr;
        BuildController& build_;
    };
}
