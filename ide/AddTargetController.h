#pragma once

#include "IdeContext.h"

#include <ProjectModel.h>
#include <build/session.h>

#include <newui/controllers.h>

#include <chrono>
#include <memory>
#include <string>

namespace codetools
{
    class BobProjectModel;
    class BuildController;
    class CMakeProjectModel;
    class CreateHostController;
    class ExplorerController;

    // The "+" of the explorer's Products view (docs/ide-plan.md, "Add Target"): gives the view the model of the folder's build
    // system, and has the create host carry out what that plans, asking its question first.
    class AddTargetController : public newui::Controller
    {
    public:
        // How long after a configure a row may still say "configuring...", when CMake's answer doesn't mention it.
        static constexpr std::chrono::seconds kAnswerWait{ 15 };

        // After the build's, the explorer's and the create host's bind().
        void bind(IdeContext& context, BuildController& build, ExplorerController& explorer, CreateHostController& creator);

    protected:
        void beforeDestruction() override;

    private:
        // The model of the folder's backend; another one when that has changed.
        void chooseModel();
        void add(const CodeToolsVsix::ProjectAdd& where, const std::string& name, std::string& error);
        void runFinished(const build::Status& status);

        IdeContext* context_ = nullptr;
        BuildController* build_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        CreateHostController* creator_ = nullptr;
        CMakeProjectModel* cmake_ = nullptr;   // owned by this
        BobProjectModel* bob_ = nullptr;       // owned by this
        std::shared_ptr<build::Backend> bobBackend_;   // the one bob_ last read the folder for: each change of bob.json5 makes a new one
    };
}
