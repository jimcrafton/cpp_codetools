#pragma once

#include "NewFile.h"
#include "ProjectTemplates.h"

#include <scripting/idehosts.h>

#include <ProjectModel.h>

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace codetools
{
    // New File, Add Target and New Project, for the dialogs, MCP and Python (docs/ide-plan.md): checks, plans, writes. What it
    // needs of the window is virtual, so it is tested without one.
    // Base: scripting::CreateHost (plain data, no UI). Owner: it is a base of CreateHostController.
    class ProjectCreator : public scripting::CreateHost
    {
    public:
        scripting::CreateResult newFile(const scripting::NewFileSpec& spec, bool dryRun) override;
        scripting::CreateResult addTarget(const scripting::NewTargetSpec& spec, bool dryRun, bool yes) override;
        std::vector<scripting::ProjectTemplateInfo> templates() override;
        scripting::CreateResult newProject(const scripting::NewProjectSpec& spec, bool dryRun) override;

        // The Products view's "+": a new target, or an item of a target's list, as the project's model plans it.
        scripting::CreateResult addToProject(const CodeToolsVsix::ProjectAdd& where, const std::string& name, bool dryRun, bool yes);
        // The shipped ones, then the user's own. One that can't be used is logged and left out.
        std::vector<ProjectTemplate> projectTemplates() const;
        // The user's folders by name, which a template's field starts with.
        virtual std::map<std::string, std::filesystem::path> namedFolders() const = 0;

    protected:
        struct TemplateFolders
        {
            std::filesystem::path shipped;
            std::filesystem::path own;   // "" for none
        };

        virtual std::filesystem::path folder() const = 0;   // the open one; "" for none
        // The open project as CMake describes it; null for one it doesn't build or hasn't configured.
        virtual std::shared_ptr<const cmakemodel::Model> cmake() const = 0;
        virtual CodeToolsVsix::ProjectModel* projectModel() const = 0;
        virtual TemplateFolders templateFolders() const = 0;
        virtual void log(const std::string& line) const = 0;
        virtual bool unsaved(const std::filesystem::path& file) const = 0;
        virtual void show(const std::filesystem::path& file) = 0;
        virtual void projectFilesEdited() = 0;   // they may be open in tabs
        virtual void save(const std::filesystem::path& file) = 0;
        virtual bool configure(std::string& error) = 0;
        // Before another folder opens: false when the user would rather stay.
        virtual bool mayLeaveFolder() = 0;
        virtual void openProject(const std::filesystem::path& folder, const NewProject& project) = 0;
        virtual bool openedWithCMake() const = 0;

    private:
        // `path`, which may be relative to the open folder.
        std::filesystem::path resolve(const std::string& path) const;
        scripting::FileEdit created(const std::filesystem::path& file, const std::string& text) const;
        scripting::FileEdit changed(const std::filesystem::path& file, const std::wstring& before, const std::vector<cmakemodel::TextEdit>& edits) const;
    };
}
