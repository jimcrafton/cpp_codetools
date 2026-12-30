#pragma once

#include "Workspace.h"

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <filesystem>
#include <optional>
#include <string>

namespace codetools
{
    // How one target is run and debugged: arguments, working folder, extra environment. The chrome is
    // Resources/launchsettings.newui; result() is captured when Save is pressed.
    class LaunchSettingsDialog : public newui::Dialog
    {
    public:
        LaunchSettingsDialog();

        // Seeds the fields; call before showModal(). folder: the opened one, which a relative working folder starts from.
        void setContext(const LaunchSettings& settings, const std::filesystem::path& folder);
        const std::optional<LaunchSettings>& result() const { return result_; }

    private:
        LaunchSettings read() const;
        void accept();

        std::string target_;
        std::filesystem::path folder_;
        std::optional<LaunchSettings> result_;
        // Owned by the dialog's view tree.
        newui::Label* targetLabel_ = nullptr;
        newui::TextField* args_ = nullptr;
        newui::TextField* cwd_ = nullptr;
        newui::TextControl* env_ = nullptr;
        newui::TextControl* files_ = nullptr;
        newui::Label* hint_ = nullptr;
    };
}
