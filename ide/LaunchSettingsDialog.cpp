#include "LaunchSettingsDialog.h"

#include "RunTarget.h"

#include <newui/bundle.h>
#include <newui/fontmanager.h>
#include <newui/utils.h>

#include <sstream>

namespace codetools
{
    namespace
    {
        std::u16string fromLines(const std::vector<std::string>& entries)
        {
            std::string text;
            for (const std::string& entry : entries)
            {
                text += entry + "\n";
            }
            return newui::utf8ToUtf16(text);
        }

        std::vector<std::string> toLines(const std::u16string& text)
        {
            std::vector<std::string> entries;
            std::istringstream lines(newui::utf16ToUtf8(text));
            std::string line;
            while (std::getline(lines, line))
            {
                const std::size_t start = line.find_first_not_of(" \t\r");
                const std::size_t end = line.find_last_not_of(" \t\r");
                if (start != std::string::npos)
                {
                    entries.push_back(line.substr(start, end - start + 1));
                }
            }
            return entries;
        }
    }

    LaunchSettingsDialog::LaunchSettingsDialog()
    {
        setName("launchsettings");
        newui::Bundle::instance().loadDialog(*this);
        targetLabel_ = rootView().findView<newui::Label>("launchTarget");
        args_ = rootView().findView<newui::TextField>("launchArgs");
        cwd_ = rootView().findView<newui::TextField>("launchCwd");
        env_ = rootView().findView<newui::TextControl>("launchEnv");
        files_ = rootView().findView<newui::TextControl>("launchFiles");
        hint_ = rootView().findView<newui::Label>("launchHint");
        for (newui::TextControl* lines : {env_, files_})
        {
            if (lines != nullptr)
            {
                lines->setFont(newui::FontManager::monospaceFont(12.0f));
            }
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
        if (targetLabel_ == nullptr || args_ == nullptr || cwd_ == nullptr || env_ == nullptr || files_ == nullptr)
        {
            return;
        }
        targetLabel_->setText("Target: " + settings.target);
        args_->setText(newui::utf8ToUtf16(settings.args));
        cwd_->setText(newui::utf8ToUtf16(settings.cwd));
        env_->setText(fromLines(settings.env));
        files_->setText(fromLines(settings.hostFiles));
    }

    LaunchSettings LaunchSettingsDialog::read() const
    {
        LaunchSettings settings;
        settings.target = target_;
        if (args_ == nullptr || cwd_ == nullptr || env_ == nullptr || files_ == nullptr)
        {
            return settings;
        }
        settings.args = newui::utf16ToUtf8(args_->text());
        settings.cwd = newui::utf16ToUtf8(cwd_->text());
        settings.env = toLines(env_->text());
        settings.hostFiles = toLines(files_->text());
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
