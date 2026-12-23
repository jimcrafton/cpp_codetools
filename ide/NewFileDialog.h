#pragma once

#include "NewFile.h"

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace codetools
{
    // New File: name, kind, folder and the target a .cpp is added to. The chrome is Resources/newfile.newui; every edit
    // checks the request again and says what Create would make, or why it can't. result() is captured by Create.
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class NewFileDialog : public newui::Dialog
    {
    public:
        NewFileDialog();

        // Before showModal(). project: the opened folder ("" for none). cmake: null hides the target row.
        void setContext(const std::filesystem::path& folder, const std::filesystem::path& project, std::shared_ptr<const cmakemodel::Model> cmake);
        const std::optional<NewFileRequest>& result() const { return result_; }

    private:
        NewFileRequest read() const;
        void refresh();
        void refreshTargets();
        void browse();
        void accept();
        void showHint(const std::string& text);

        std::filesystem::path project_;
        std::shared_ptr<const cmakemodel::Model> cmake_;
        std::filesystem::path targetsFolder_;   // the folder the target list was made for
        bool updating_ = false;
        std::optional<NewFileRequest> result_;
        // Owned by the dialog's view tree.
        newui::TextField* name_ = nullptr;
        newui::DropDownList* kind_ = nullptr;
        newui::TextField* folder_ = nullptr;
        newui::Label* targetLabel_ = nullptr;
        newui::DropDownList* target_ = nullptr;
        newui::StringListModel* targets_ = nullptr;   // the first row: no target
        newui::Label* hint_ = nullptr;
        newui::Button* create_ = nullptr;
    };
}
