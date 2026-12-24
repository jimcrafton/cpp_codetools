#include "NewProjectController.h"

#include "CommandsController.h"
#include "ExplorerController.h"
#include "NewProjectDialog.h"
#include "Session.h"
#include "hosts/CreateHostController.h"

#include <paths/paths.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/utils.h>

namespace codetools
{
    void NewProjectController::bind(IdeContext& context, CreateHostController& creator, ExplorerController& explorer, Session& session)
    {
        context_ = &context;
        creator_ = &creator;
        explorer_ = &explorer;
        session_ = &session;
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
        std::vector<ProjectTemplate> templates = creator_->projectTemplates();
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
            NewProjectDialog dialog(std::move(templates), defaultLocation(), creator_->namedFolders());
            dialog.showModal(context_->frame);
            asked = dialog.result();
        }
        if (!asked)
        {
            return;
        }
        scripting::NewProjectSpec spec;
        spec.projectTemplate = asked->from.id;
        spec.name = asked->request.name;
        spec.folder = asked->request.location.u8string();
        if (!asked->from.option.id.empty())
        {
            spec.options.push_back({asked->from.option.id, asked->request.option});
        }
        if (!asked->from.local.label.empty())
        {
            spec.fields.push_back({asked->from.local.name, asked->request.local.u8string()});
        }
        // Kept from the start: opening the folder writes the session.
        const std::string before = session_->newProjectLocation;
        session_->newProjectLocation = spec.folder;
        bool made = false;
        try
        {
            const scripting::CreateResult result = creator_->newProject(spec, false);
            made = result.applied;
            if (made)
            {
                context_->status(result.summary);
            }
        }
        catch (const scripting::HostError& e)
        {
            warn(e.what());
        }
        if (!made)
        {
            session_->newProjectLocation = before;
        }
    }
}
