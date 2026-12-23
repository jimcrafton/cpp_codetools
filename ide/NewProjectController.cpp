#include "NewProjectController.h"

#include "BuildController.h"
#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "NewProjectDialog.h"
#include "OutputController.h"
#include "Session.h"

#include <Settings.h>

#include <build/cmakebackend.h>
#include <build/directories.h>
#include <paths/paths.h>

#include <newui/bundle.h>
#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/utils.h>

namespace codetools
{
    void NewProjectController::bind(IdeContext& context, BuildController& build, ExplorerController& explorer, Session& session,
                                    const std::filesystem::path& userTemplates)
    {
        context_ = &context;
        build_ = &build;
        explorer_ = &explorer;
        session_ = &session;
        userTemplates_ = userTemplates;
        context.commands->add({"file.newProject", [this]() { newProject(); }});
    }

    std::filesystem::path NewProjectController::defaultLocation() const
    {
        const auto usable = [](const std::filesystem::path& folder) {
            std::error_code ec;
            return folder.is_absolute() && paths::CheckedPath::check(folder.wstring()).isLocal() && std::filesystem::is_directory(folder, ec);
        };
        for (const std::filesystem::path& folder : {std::filesystem::u8path(session_->newProjectLocation),
                                                    std::filesystem::u8path(explorer_->folder()).lexically_normal().parent_path()})
        {
            if (usable(folder))
            {
                return folder;
            }
        }
        return std::filesystem::u8path(newui::SpecialFolders::documents());
    }

    void NewProjectController::newProject()
    {
        std::vector<std::string> problems;
        std::vector<ProjectTemplate> templates = readTemplates(std::filesystem::u8path(newui::Bundle::instance().resourcesDir()) / "templates", problems);
        if (!userTemplates_.empty())
        {
            for (ProjectTemplate& own : readTemplates(userTemplates_, problems))
            {
                templates.push_back(std::move(own));
            }
        }
        for (const std::string& problem : problems)
        {
            OutputController::append(problem);
        }
        const auto warn = [this](const std::string& text) {
            newui::Dialog::showMessageBox(context_->frame->frameHandle(), text, "New Project", newui::MessageBoxButtons::Ok, newui::MessageBoxIcon::Warning);
        };
        if (templates.empty())
        {
            warn("There are no project templates (Resources\\templates beside the IDE).");
            return;
        }

        std::optional<NewProjectDialog::Result> asked;
        {
            std::map<std::string, std::filesystem::path> named = build::directories().named;
            if (const std::wstring bob = CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kBobRoot); !bob.empty())
            {
                named.emplace("bob", bob);   // a named folder of that name wins
            }
            NewProjectDialog dialog(std::move(templates), defaultLocation(), std::move(named));
            dialog.showModal(context_->frame);
            asked = dialog.result();
        }
        if (!asked)
        {
            return;
        }
        NewProject project;
        std::string error;
        if (!newProjectFiles(asked->from, asked->request, project, error))
        {
            warn("The template " + asked->from.name + " can't be used: " + error);
            return;
        }
        // Leaving the open folder may ask about unsaved class edits: before anything is written.
        if (!context_->documents->settleHiddenBuffers())
        {
            return;
        }
        if (!writeNewFiles(project.files, error))
        {
            warn(error);
            return;
        }
        session_->newProjectLocation = asked->request.location.u8string();
        const std::filesystem::path folder = asked->request.folder();
        std::string made = "Created " + folder.u8string();
        explorer_->openFolder(folder.u8string());
        if (!project.preset.empty())
        {
            build_->select(project.preset);
        }
        build_->setPreferredTarget(project.target);   // selected once the targets are read
        const std::shared_ptr<build::Backend> backend = build_->session().backend();
        if (backend != nullptr && backend->kind() == build::CMakeBackend::kKind && !build_->run(build::Action::Configure, "", error))
        {
            made += " (not configured: " + error + ")";
        }
        context_->documents->open(project.open.wstring());
        context_->status(made);
    }
}
