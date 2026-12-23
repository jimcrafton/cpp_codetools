#pragma once

#include "ProjectTemplates.h"

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // New Project: template, name, location and the template's option. The chrome is Resources/newproject.newui; every edit
    // checks the request again and says what Create would make, or why it can't. result() is captured by Create.
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class NewProjectDialog : public newui::Dialog
    {
    public:
        struct Result
        {
            ProjectTemplate from;
            NewProjectRequest request;
        };

        // templates: at least one. named: the user's own folders, by name, for the templates that can use one.
        NewProjectDialog(std::vector<ProjectTemplate> templates, const std::filesystem::path& location,
                         std::map<std::string, std::filesystem::path> named);
        const std::optional<Result>& result() const { return result_; }

    private:
        const ProjectTemplate& chosen() const;
        NewProjectRequest read() const;
        // Another template: its option and local folder.
        void showTemplate();
        void refresh();
        void browse(newui::TextField& field, const std::string& title);
        void accept();

        std::vector<ProjectTemplate> templates_;
        std::map<std::string, std::filesystem::path> named_;
        std::optional<Result> result_;
        // Owned by the dialog's view tree.
        newui::DropDownList* template_ = nullptr;
        newui::TextField* name_ = nullptr;
        newui::TextField* location_ = nullptr;
        newui::SubView* optionRow_ = nullptr;
        newui::Toggle* option_ = nullptr;
        newui::Label* optionLabel_ = nullptr;
        newui::Label* localLabel_ = nullptr;
        newui::SubView* localRow_ = nullptr;
        newui::TextField* local_ = nullptr;
        newui::Label* hint_ = nullptr;
        newui::Button* create_ = nullptr;
    };
}
