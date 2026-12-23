#pragma once

#include "NewFile.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace codetools
{
    // New Project's templates (docs/ide-plan.md, "New Project"). A template is a folder: template.json5, and the project's
    // files as they are written. In their text and names {{name}} is the project's name and {{ident}} the same as a C++
    // identifier; a line that starts with {{if <option id>}} is kept, without that, only when the option is ticked. Any
    // other {{word}} is a mistake. A folder whose name starts with '_' is no template: it holds files for others (`base`).
    // Nothing in a template is run, and it writes only below the new folder. No UI. Text is UTF-8.

    // The one thing the dialog lets the user tick.
    struct TemplateOption
    {
        std::string id;       // "" for none
        std::string label;
        std::string folder;   // written only when ticked
    };

    struct ProjectTemplate
    {
        static constexpr const char* kDescription = "template.json5";
        static constexpr const char* kCMakeNames = "cmake";
        static constexpr const char* kBobNames = "bob";
        static constexpr std::size_t kMaxFiles = 500;
        static constexpr std::uintmax_t kMaxFileBytes = 1024 * 1024;

        std::string name;          // the dialog's list
        std::string description;
        int order = 1000;          // smallest first, then by name
        std::string names;         // whose names the project's must be: "cmake" or "bob"
        std::string base;          // a folder beside this one whose files are written too; "" for none
        std::string open;          // the file to show after
        TemplateOption option;

        std::filesystem::path folder;   // where it was read from
    };

    struct NewProjectRequest
    {
        std::string name;
        std::filesystem::path location;   // the project's folder is made in it
        bool option = false;

        std::filesystem::path folder() const { return (location / std::filesystem::u8path(name)).lexically_normal(); }
    };

    struct NewProject
    {
        std::vector<NewFileText> files;
        std::filesystem::path open;
    };

    // The templates in the folders under `root` (none when it isn't there). One that can't be used is left out, with why in
    // `problems`.
    std::vector<ProjectTemplate> readTemplates(const std::filesystem::path& root, std::vector<std::string>& problems);

    // Why the project can't be made; "" when it can. A location that is not on this computer is refused before anything
    // looks at it.
    std::string checkNewProject(const ProjectTemplate& from, const NewProjectRequest& request);

    // The project's files. False, with `error`, when the template is wrong.
    bool newProjectFiles(const ProjectTemplate& from, const NewProjectRequest& request, NewProject& out, std::string& error);
}
