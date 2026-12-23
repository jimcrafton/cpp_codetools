#pragma once

#include "IdeContext.h"

#include <ProjectModel.h>
#include <build/session.h>

#include <newui/controllers.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace codetools
{
    class BobProjectModel;
    class BuildController;
    class CMakeProjectModel;
    class ExplorerController;

    // The "+" of the explorer's Products view (docs/ide-plan.md, "Add Target"): gives the view the model of the folder's build
    // system, and carries out what that plans: files written, edits applied, a configure when it needs one, the new file open.
    class AddTargetController : public newui::Controller
    {
    public:
        // How long after a configure a row may still say "configuring...", when CMake's answer doesn't mention it.
        static constexpr std::chrono::seconds kAnswerWait{ 15 };

        // After the build's and the explorer's bind().
        void bind(IdeContext& context, BuildController& build, ExplorerController& explorer);

    protected:
        void beforeDestruction() override;

    private:
        // The model of the folder's backend; another one when that has changed.
        void chooseModel();
        void add(const CodeToolsVsix::ProjectAdd& where, const std::string& name, std::string& error);
        // All of the plan, or nothing and why.
        bool apply(const CodeToolsVsix::ProjectAddPlan& plan, const std::map<std::wstring, std::uint64_t>& versions, std::string& error);
        void runFinished(const build::Status& status);

        IdeContext* context_ = nullptr;
        BuildController* build_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        CMakeProjectModel* cmake_ = nullptr;   // owned by this
        BobProjectModel* bob_ = nullptr;       // owned by this
        std::shared_ptr<build::Backend> bobBackend_;   // the one bob_ last read the folder for: each change of bob.json5 makes a new one
    };
}
