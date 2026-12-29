#include "DebugDialogs.h"

#include "TextEncoding.h"

#include <newui/bundle.h>
#include <newui/models.h>
#include <newui/utils.h>

#include <system_error>

namespace CodeToolsVsix
{
    std::string checkLaunchExe(const std::filesystem::path& exe)
    {
        if (exe.empty())
        {
            return "Enter the program to debug";
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(exe, ec))
        {
            return "No such file: " + wideToUtf8(exe.wstring());
        }
        return {};
    }

    // ---- DebugLaunchDialog ----

    DebugLaunchDialog::DebugLaunchDialog()
    {
        setName("debuglaunch");
        newui::Bundle::instance().loadDialog(*this);
        buildChrome();
    }

    void DebugLaunchDialog::buildChrome()
    {
        exeField_ = rootView().findView<newui::TextField>("exeInput");
        argsField_ = rootView().findView<newui::TextField>("argsInput");
        cwdField_ = rootView().findView<newui::TextField>("cwdInput");
        symbolsField_ = rootView().findView<newui::TextField>("symbolsInput");
        hintLabel_ = rootView().findView<newui::Label>("hintLabel");
        startButton_ = rootView().findView<newui::Button>("startButton");
        cancelButton_ = rootView().findView<newui::Button>("cancelButton");
        browseButton_ = rootView().findView<newui::Button>("browseButton");
        sourceLabel_ = rootView().findView<newui::Label>("sourceLabel");
        targetRow_ = rootView().findView<newui::SubView>("targetRow");
        buildToggle_ = rootView().findView<newui::Toggle>("buildFirst");
        saveToggle_ = rootView().findView<newui::Toggle>("saveSettings");
        if (buildToggle_ != nullptr)
        {
            buildToggle_->onCheckedChanged.add([this](newui::Toggle&)
            {
                refreshHint();
                return newui::SyncReturn::Handled;
            });
        }

        for (newui::TextField* field : { exeField_, argsField_, cwdField_, symbolsField_ })
        {
            if (field == nullptr)
            {
                continue;
            }
            field->onReturnPressed.add([this](newui::TextField&)
            {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        if (exeField_ != nullptr)
        {
            exeField_->model().onChanged.add([this](newui::Model&)
            {
                if (!settingFields_)
                {
                    refreshHint();
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (startButton_ != nullptr)
        {
            startButton_->onClick.add([this](newui::Control&)
            {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        if (cancelButton_ != nullptr)
        {
            cancelButton_->onClick.add([this](newui::Control&)
            {
                cancel();
                return newui::SyncReturn::Handled;
            });
        }
        if (browseButton_ != nullptr)
        {
            browseButton_->onClick.add([this](newui::Control&)
            {
                if (browse_)
                {
                    const std::filesystem::path picked = browse_();
                    if (!picked.empty())
                    {
                        exeField_->setText(newui::fromWide(picked.wstring()));
                    }
                }
                return newui::SyncReturn::Handled;
            });
        }
    }

    void DebugLaunchDialog::setFieldText(newui::TextField* field, const std::string& text)
    {
        if (field == nullptr)
        {
            return;
        }
        const bool was = settingFields_;
        settingFields_ = true;
        field->setText(newui::utf8ToUtf16(text));
        settingFields_ = was;
    }

    void DebugLaunchDialog::setContext(const DebugLaunchChoice& previous, const DebugLaunchSource& source)
    {
        source_ = source;
        targetExe_ = previous.exe;
        if (sourceLabel_ != nullptr)
        {
            sourceLabel_->setText(source.text);
            sourceLabel_->setVisible(!source.text.empty());
        }
        if (buildToggle_ != nullptr)
        {
            buildToggle_->setChecked(source.target && !source.built);
        }
        setFieldText(exeField_, wideToUtf8(previous.exe.wstring()));
        setFieldText(argsField_, previous.args);
        setFieldText(cwdField_, wideToUtf8(previous.cwd.wstring()));
        setFieldText(symbolsField_, previous.symbolPath);
        refreshHint();
    }

    bool DebugLaunchDialog::isTargetsProgram() const
    {
        return source_.target && exeField_ != nullptr && std::filesystem::path(exeField_->text()) == targetExe_;
    }

    void DebugLaunchDialog::refreshHint()
    {
        const bool targets = isTargetsProgram();
        if (targetRow_ != nullptr)
        {
            targetRow_->setVisible(targets);
        }
        const bool builds = targets && buildToggle_ != nullptr && buildToggle_->isChecked();
        const std::filesystem::path exe = exeField_ != nullptr ? std::filesystem::path(exeField_->text()) : std::filesystem::path();
        const std::string problem = builds ? std::string() : checkLaunchExe(exe);
        canStart_ = problem.empty();
        hint_ = builds ? "Builds the target, then starts it under the debugger" : canStart_ ? "Starts the program under the debugger and stops at its first instruction" : "! " + problem;
        if (hintLabel_ != nullptr)
        {
            hintLabel_->setText(hint_);
        }
        if (startButton_ != nullptr)
        {
            startButton_->setEnabled(canStart_);
        }
    }

    bool DebugLaunchDialog::accept()
    {
        refreshHint();
        if (!canStart_)
        {
            return false;
        }
        DebugLaunchChoice choice;
        choice.exe = exeField_->text();
        choice.args = newui::utf16ToUtf8(argsField_ != nullptr ? argsField_->text() : std::u16string());
        choice.cwd = cwdField_ != nullptr ? std::filesystem::path(cwdField_->text()) : std::filesystem::path();
        choice.symbolPath = newui::utf16ToUtf8(symbolsField_ != nullptr ? symbolsField_->text() : std::u16string());
        choice_ = choice;   // captured now, while the controls still exist
        startsTarget_ = isTargetsProgram();
        buildFirst_ = startsTarget_ && buildToggle_ != nullptr && buildToggle_->isChecked();
        saveSettings_ = startsTarget_ && saveToggle_ != nullptr && saveToggle_->isChecked();
        close(newui::DialogResult::Ok);
        return true;
    }

    void DebugLaunchDialog::cancel()
    {
        close(newui::DialogResult::Cancel);
    }

    // ---- DebugAttachDialog ----

    DebugAttachDialog::DebugAttachDialog()
    {
        setName("debugattach");
        newui::Bundle::instance().loadDialog(*this);
        buildChrome();
    }

    void DebugAttachDialog::buildChrome()
    {
        filterField_ = rootView().findView<newui::TextField>("filterInput");
        symbolsField_ = rootView().findView<newui::TextField>("symbolsInput");
        processList_ = rootView().findView<newui::ListView>("processList");
        hintLabel_ = rootView().findView<newui::Label>("hintLabel");
        attachButton_ = rootView().findView<newui::Button>("attachButton");
        cancelButton_ = rootView().findView<newui::Button>("cancelButton");
        refreshButton_ = rootView().findView<newui::Button>("refreshButton");

        if (processList_ != nullptr)
        {
            processList_->setModel(new newui::StringListModel());
            processList_->onSelectionChanged.add([this](newui::ListView&)
            {
                refreshHint();
                return newui::SyncReturn::Handled;
            });
        }
        if (filterField_ != nullptr)
        {
            filterField_->model().onChanged.add([this](newui::Model&)
            {
                refresh();
                return newui::SyncReturn::Handled;
            });
            filterField_->onReturnPressed.add([this](newui::TextField&)
            {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        if (attachButton_ != nullptr)
        {
            attachButton_->onClick.add([this](newui::Control&)
            {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        if (cancelButton_ != nullptr)
        {
            cancelButton_->onClick.add([this](newui::Control&)
            {
                cancel();
                return newui::SyncReturn::Handled;
            });
        }
        if (refreshButton_ != nullptr)
        {
            refreshButton_->onClick.add([this](newui::Control&)
            {
                refresh();
                return newui::SyncReturn::Handled;
            });
        }
    }

    void DebugAttachDialog::setContext(const std::string& symbolPath)
    {
        if (symbolsField_ != nullptr)
        {
            symbolsField_->setText(newui::utf8ToUtf16(symbolPath));
        }
        refresh();
    }

    void DebugAttachDialog::refresh()
    {
        const std::string filter = filterField_ != nullptr ? newui::utf16ToUtf8(filterField_->text()) : std::string();
        processes_ = DebugController::listProcesses(filter);
        if (processList_ != nullptr)
        {
            auto* model = dynamic_cast<newui::StringListModel*>(processList_->model());
            if (model != nullptr)
            {
                processList_->clearSelection();
                model->clear();
                for (const DebugController::ProcessEntry& p : processes_)
                {
                    model->addItem(p.name + "  (" + std::to_string(p.pid) + ")");
                }
            }
        }
        refreshHint();
    }

    void DebugAttachDialog::selectRow(std::size_t index)
    {
        if (processList_ != nullptr && index < processes_.size())
        {
            processList_->setSelectedIndex(index);
        }
    }

    void DebugAttachDialog::refreshHint()
    {
        std::optional<std::size_t> row = processList_ != nullptr ? processList_->selectedIndex() : std::nullopt;
        canAttach_ = row.has_value() && *row < processes_.size();
        if (canAttach_)
        {
            const DebugController::ProcessEntry& p = processes_[*row];
            hint_ = "Attach to " + p.name + " (pid " + std::to_string(p.pid) + ") and stop it";
        }
        else
        {
            hint_ = "! Select a process";
        }
        if (hintLabel_ != nullptr)
        {
            hintLabel_->setText(hint_);
        }
        if (attachButton_ != nullptr)
        {
            attachButton_->setEnabled(canAttach_);
        }
    }

    bool DebugAttachDialog::accept()
    {
        refreshHint();
        if (!canAttach_)
        {
            return false;
        }
        DebugAttachChoice choice;
        choice.pid = processes_[*processList_->selectedIndex()].pid;
        choice.symbolPath = newui::utf16ToUtf8(symbolsField_ != nullptr ? symbolsField_->text() : std::u16string());
        choice_ = choice;
        close(newui::DialogResult::Ok);
        return true;
    }

    void DebugAttachDialog::cancel()
    {
        close(newui::DialogResult::Cancel);
    }
}
