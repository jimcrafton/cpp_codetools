#include "AddTargetController.h"

#include "BobProjectModel.h"
#include "BuildController.h"
#include "CMakeProjectModel.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "NewFile.h"

#include <build/bobbackend.h>
#include <build/cmakebackend.h>

#include <DocumentEditService.h>
#include <ProjectExplorer.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>

using namespace CodeToolsVsix;

namespace codetools
{
    void AddTargetController::bind(IdeContext& context, BuildController& build, ExplorerController& explorer)
    {
        context_ = &context;
        build_ = &build;
        explorer_ = &explorer;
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
        ProjectModel* model = explorer_->explorer()->projectModel();
        DocumentEditService& documents = documentEditService();
        // The live text, with its version for the write's check. The editor and disk routes answer before getText returns.
        std::map<std::wstring, std::uint64_t> versions;
        const cmakemodel::ReadText read = [&](const std::filesystem::path& path) -> std::optional<std::wstring> {
            std::optional<std::wstring> text;
            documents.getText(path, [&](EditStatus status, DocumentSnapshot snapshot) {
                if (status == EditStatus::Ok)
                {
                    versions[path.wstring()] = snapshot.version;
                    text = std::move(snapshot.text);
                }
            });
            return text;
        };
        const ProjectAddPlan plan = model->plan(where, name, read);
        if (!plan.refused.empty())
        {
            error = plan.refused;
            return;
        }
        if (!plan.question.empty() && newui::Dialog::showMessageBox(context_->frame->frameHandle(), plan.question, "Add " + plan.row,
                                                                    newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Question) != newui::DialogResult::Yes)
        {
            return;
        }
        if (!apply(plan, versions, error))
        {
            return;
        }
        std::string made = "Added " + plan.row + (where.target.empty() ? std::string() : " to " + where.target);
        if (model->configures())
        {
            context_->documents->tabs().refreshTitles();   // CMakeLists.txt may be open
            model->setPending({where, plan.row, "configuring..."});
            std::string why;
            if (!build_->run(build::Action::Configure, "", why))
            {
                model->clearPending();
                made += "; it shows after the next Configure (" + why + ")";
            }
        }
        else
        {
            for (const cmakemodel::FileEdits& file : plan.edits)
            {
                context_->documents->saveFile(file.path.wstring());   // the project is read from disk
            }
            model->filesChanged();
        }
        if (!plan.open.empty())
        {
            context_->documents->open(plan.open.wstring());
        }
        context_->status(made);
    }

    bool AddTargetController::apply(const ProjectAddPlan& plan, const std::map<std::wstring, std::uint64_t>& versions, std::string& error)
    {
        std::vector<NewFileText> files;
        for (const cmakemodel::NewFile& file : plan.files)
        {
            files.push_back({file.path, file.text});
        }
        std::vector<std::filesystem::path> made;
        if (!writeNewFiles(files, error, &made))
        {
            return false;
        }
        std::vector<FileEdits> edits;
        for (const cmakemodel::FileEdits& file : plan.edits)
        {
            FileEdits out;
            out.path = file.path;
            const auto version = versions.find(file.path.wstring());
            out.expectedVersion = version != versions.end() ? version->second : 0;
            for (const cmakemodel::TextEdit& e : file.edits)
            {
                out.edits.push_back({e.offset, e.length, e.text});
            }
            edits.push_back(std::move(out));
        }
        EditStatus status = EditStatus::IoError;
        documentEditService().applyGroup(std::move(edits), [&status](EditStatus result, std::size_t) { status = result; });
        if (status == EditStatus::Ok)
        {
            return true;
        }
        removeNewFiles(made);
        error = status == EditStatus::VersionMismatch ? "A file changed meanwhile; try again."
              : status == EditStatus::Rejected ? "The editor refused the change (read-only?)."
              : "The project's files could not be changed (read-only, or not UTF-8?).";
        return false;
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
