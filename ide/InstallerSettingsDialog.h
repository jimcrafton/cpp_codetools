#pragma once

#include <build/installerconfig.h>

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <filesystem>
#include <optional>
#include <string>

namespace codetools
{
    // Build > Installer Settings: the common part of installer.json5 (build/installerconfig.h). The chrome is
    // Resources/installersettings.newui; result() is captured when Save is pressed, and the caller writes the file.
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class InstallerSettingsDialog : public newui::Dialog
    {
    public:
        // config: the file's, or suggestions for a new one. What the file says and the dialog can't show is disabled.
        // place: the file's path from the project's folder; exists: it is there already.
        InstallerSettingsDialog(const build::InstallerConfig& config, std::filesystem::path folder, std::string place, bool exists);
        const std::optional<build::InstallerSettings>& result() const { return result_; }
        // Where the settings are to be, with forward slashes. Another file that exists already: the caller shows that one's settings,
        // and result() doesn't count.
        const std::string& place() const { return place_; }

    private:
        build::InstallerSettings read() const;
        std::string typedPlace() const;
        bool isOtherFile(const std::string& place) const;   // exists, and isn't the one shown
        std::string problem() const;
        void refresh();
        void accept();

        std::optional<build::InstallerSettings> result_;
        std::filesystem::path folder_;
        std::string place_;
        bool exists_ = false;
        std::string note_;   // what the hint says while nothing is wrong
        // Owned by the dialog's view tree.
        newui::TextField* id_ = nullptr;
        newui::TextField* name_ = nullptr;
        newui::TextField* publisher_ = nullptr;
        newui::TextField* version_ = nullptr;
        newui::DropDownList* scope_ = nullptr;
        newui::TextField* icon_ = nullptr;
        newui::TextField* program_ = nullptr;
        newui::TextField* extension_ = nullptr;
        newui::TextField* typeName_ = nullptr;
        newui::TextField* file_ = nullptr;
        newui::Label* hint_ = nullptr;
        newui::Button* save_ = nullptr;
    };
}
