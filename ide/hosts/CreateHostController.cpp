#include "CreateHostController.h"

#include "../BuildController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../OutputController.h"
#include "DocumentLookup.h"

#include <build/cmakebackend.h>
#include <build/directories.h>

#include <DocumentTabs.h>
#include <NativeEditor.h>
#include <ProjectExplorer.h>
#include <Settings.h>

#include <newui/bundle.h>

namespace codetools
{
    void CreateHostController::bind(IdeContext& context, const std::filesystem::path& ownTemplates)
    {
        context_ = &context;
        ownTemplates_ = ownTemplates;
    }

    std::map<std::string, std::filesystem::path> CreateHostController::namedFolders() const
    {
        std::map<std::string, std::filesystem::path> named = build::directories().named;
        if (const std::wstring bob = CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kBobRoot); !bob.empty())
        {
            named.emplace("bob", bob);   // a named folder of that name wins
        }
        return named;
    }

    std::shared_ptr<const cmakemodel::Model> CreateHostController::cmake() const
    {
        const std::shared_ptr<build::CMakeBackend> backend = build_.session().cmakeBackend();
        return backend != nullptr ? backend->model() : nullptr;
    }

    std::filesystem::path CreateHostController::folder() const
    {
        return std::filesystem::u8path(explorer_.folder());
    }

    CodeToolsVsix::ProjectModel* CreateHostController::projectModel() const
    {
        return explorer_.explorer() != nullptr ? explorer_.explorer()->projectModel() : nullptr;
    }

    ProjectCreator::TemplateFolders CreateHostController::templateFolders() const
    {
        return {std::filesystem::u8path(newui::Bundle::instance().resourcesDir()) / "templates", ownTemplates_};
    }

    void CreateHostController::log(const std::string& line) const
    {
        OutputController::append(line);
    }

    bool CreateHostController::unsaved(const std::filesystem::path& file) const
    {
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        const std::size_t index = tabIndexOf(tabs, file.u8string());
        return index != static_cast<std::size_t>(-1) && tabs.editorAt(index) != nullptr && tabs.editorAt(index)->isDirty();
    }

    void CreateHostController::show(const std::filesystem::path& file)
    {
        context_->documents->open(file.wstring());
    }

    void CreateHostController::projectFilesEdited()
    {
        context_->documents->tabs().refreshTitles();
    }

    void CreateHostController::save(const std::filesystem::path& file)
    {
        context_->documents->saveFile(file.wstring());
    }

    bool CreateHostController::configure(std::string& error)
    {
        return build_.run(build::Action::Configure, "", error);
    }

    bool CreateHostController::mayLeaveFolder()
    {
        return context_->documents->settleHiddenBuffers();
    }

    void CreateHostController::openProject(const std::filesystem::path& folder, const NewProject& project)
    {
        explorer_.openFolder(folder.u8string());
        if (!project.preset.empty())
        {
            build_.select(project.preset);
        }
        build_.setPreferredTarget(project.target);   // selected once the targets are read
    }

    bool CreateHostController::openedWithCMake() const
    {
        const std::shared_ptr<build::Backend> backend = build_.session().backend();
        return backend != nullptr && backend->kind() == build::CMakeBackend::kKind;
    }
}
