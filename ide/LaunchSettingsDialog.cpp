#include "LaunchSettingsDialog.h"

#include "RunTarget.h"

#include <newui/bundle.h>
#include <newui/fontmanager.h>
#include <newui/utils.h>

#include <sstream>

namespace codetools
{
    LaunchSettingsDialog::LaunchSettingsDialog()
    {
        setName("launchsettings");
        newui::Bundle::instance().loadDialog(*this);
        targetLabel_ = rootView().findView<newui::Label>("launchTarget");
        args_ = rootView().findView<newui::TextField>("launchArgs");
        cwd_ = rootView().findView<newui::TextField>("launchCwd");
        env_ = rootView().findView<newui::TextControl>("launchEnv");
        hint_ = rootView().findView<newui::Label>("launchHint");
        if (env_ != nullptr)
        {
            env_->setFont(newui::FontManager::monospaceFont(12.0f));
        }
        for (newui::TextField* field : {args_, cwd_})
        {
            if (field != nullptr)
            {
                field->onReturnPressed.add([this](newui::TextField&) {
                    accept();
                    return newui::SyncReturn::Handled;
                });
            }
        }
        if (auto* save = rootView().findView<newui::Button>("launchSave"))
        {
            save->onClick.add([this](newui::Control&) {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* cancel = rootView().findView<newui::Button>("launchCancel"))
        {
            cancel->onClick.add([this](newui::Control&) {
                close(newui::DialogResult::Cancel);
                return newui::SyncReturn::Handled;
            });
        }
    }

    void LaunchSettingsDialog::setContext(const LaunchSettings& settings, const std::filesystem::path& folder)
    {
        target_ = settings.target;
        folder_ = folder;
        if (targetLabel_ == nullptr || args_ == nullptr || cwd_ == nullptr || env_ == nullptr)
        {
            return;
        }
        targetLabel_->setText("Target: " + settings.target);
        args_->setText(newui::utf8ToUtf16(settings.args));
        cwd_->setText(newui::utf8ToUtf16(settings.cwd));
        std::string env;
        for (const std::string& entry : settings.env)
        {
            env += entry + "\n";
        }
        env_->setText(newui::utf8ToUtf16(env));
    }

    LaunchSettings LaunchSettingsDialog::read() const
    {
        LaunchSettings settings;
        settings.target = target_;
        if (args_ == nullptr || cwd_ == nullptr || env_ == nullptr)
        {
            return settings;
        }
        settings.args = newui::utf16ToUtf8(args_->text());
        settings.cwd = newui::utf16ToUtf8(cwd_->text());
        std::istringstream lines(newui::utf16ToUtf8(env_->text()));
        std::string line;
        while (std::getline(lines, line))
        {
            const std::size_t start = line.find_first_not_of(" \t\r");
            const std::size_t end = line.find_last_not_of(" \t\r");
            if (start != std::string::npos)
            {
                settings.env.push_back(line.substr(start, end - start + 1));
            }
        }
        return settings;
    }

    void LaunchSettingsDialog::accept()
    {
        const LaunchSettings settings = read();
        const std::string problem = checkLaunchSettings(settings, folder_);
        if (!problem.empty())
        {
            if (hint_ != nullptr)
            {
                hint_->setText("! " + problem);
            }
            return;
        }
        result_ = settings;   // captured now, while the controls still exist
        close(newui::DialogResult::Ok);
    }
}
