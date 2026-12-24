#include "AddTargetController.h"

#include "BobProjectModel.h"
#include "BuildController.h"
#include "CMakeProjectModel.h"
#include "ExplorerController.h"
#include "hosts/CreateHostController.h"

#include <build/bobbackend.h>
#include <build/cmakebackend.h>

#include <ProjectExplorer.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>

using namespace CodeToolsVsix;

namespace codetools
{
    void AddTargetController::bind(IdeContext& context, BuildController& build, ExplorerController& explorer, CreateHostController& creator)
    {
        context_ = &context;
        build_ = &build;
        explorer_ = &explorer;
        creator_ = &creator;
        cmake_ = createOwned<CMakeProjectModel>();
        bob_ = createOwned<BobProjectModel>();
        connect(explorer.explorer()->onAddToProject, [this](ProjectExplorer&, const ProjectAdd& where, const std::string& name, std::string& error) {
            add(where, name, error);
            return newui::SyncReturn::Handled;
        });
        connect(build.onSessionChanged, [this](BuildController&) {
            chooseModel();
            return newui::SyncReturn::Handled;
        });
        connect(explorer.onFolderChanging, [this](ExplorerController&, const std::string&) {
            bobBackend_.reset();   // read again, though it may be the same folder
            return newui::SyncReturn::Handled;
        });
        connect(build.onRunFinished, [this](BuildController&, const build::Status& status) {
            runFinished(status);
            return newui::SyncReturn::Handled;
        });
    }

    void AddTargetController::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::Controller::beforeDestruction();
    }

    void AddTargetController::chooseModel()
    {
        ProjectExplorer* explorer = explorer_->explorer();
        const std::shared_ptr<build::Backend> backend = build_->session().backend();
        if (explorer == nullptr)
        {
            return;
        }
        if (backend == nullptr || backend->kind() != build::BobBackend::kKind)
        {
            explorer->setProjectModel(cmake_);
            return;
        }
        explorer->setProjectModel(bob_);
        if (backend != bobBackend_)
        {
            bobBackend_ = backend;
            bob_->read(backend->folder());
        }
    }

    void AddTargetController::add(const ProjectAdd& where, const std::string& name, std::string& error)
    {
        try
        {
            scripting::CreateResult result = creator_->addToProject(where, name, false, false);
            if (!result.applied)
            {
                if (newui::Dialog::showMessageBox(context_->frame->frameHandle(), result.question, "Add " + result.target, newui::MessageBoxButtons::YesNo,
                                                  newui::MessageBoxIcon::Question) != newui::DialogResult::Yes)
                {
                    return;
                }
                result = creator_->addToProject(where, name, false, true);
            }
            context_->status(result.summary);
        }
        catch (const scripting::HostError& e)
        {
            error = e.what();
        }
    }

    void AddTargetController::runFinished(const build::Status& status)
    {
        if (status.action != build::Action::Configure || !cmake_->pending())
        {
            return;
        }
        if (!status.succeeded)
        {
            cmake_->clearPending();
            return;
        }
        cmake_->pendingRunDone();   // the explorer reads the new description now
        newui::RunLoop::current().postDelayed(this, kAnswerWait, [this]() {
            cmake_->clearPending();
            return true;
        });
    }
}
