#pragma once

#include "../IdeContext.h"
#include "../ProjectCreator.h"

#include <newui/controllers.h>

#include <filesystem>

namespace codetools
{
    class BuildController;
    class ExplorerController;

    // ProjectCreator in the IDE's window: its folder, tabs, builds and Products view.
    // Base: newui::Controller, ProjectCreator. Owner: the window's root view.
    class CreateHostController : public newui::Controller, public ProjectCreator
    {
    public:
        CreateHostController(BuildController& build, ExplorerController& explorer) : build_(build), explorer_(explorer) {}
        // ownTemplates: the folder of the user's templates ("" for none; never the opened folder's, which someone else may
        // have made).
        void bind(IdeContext& context, const std::filesystem::path& ownTemplates);

        std::map<std::string, std::filesystem::path> namedFolders() const override;
        std::shared_ptr<const cmakemodel::Model> cmake() const override;

    protected:
        std::filesystem::path folder() const override;
        CodeToolsVsix::ProjectModel* projectModel() const override;
        TemplateFolders templateFolders() const override;
        void log(const std::string& line) const override;
        bool unsaved(const std::filesystem::path& file) const override;
        void show(const std::filesystem::path& file) override;
        void projectFilesEdited() override;
        void save(const std::filesystem::path& file) override;
        bool configure(std::string& error) override;
        bool mayLeaveFolder() override;
        void openProject(const std::filesystem::path& folder, const NewProject& project) override;
        bool openedWithCMake() const override;

    private:
        IdeContext* context_ = nullptr;
        BuildController& build_;
        ExplorerController& explorer_;
        std::filesystem::path ownTemplates_;
    };
}
