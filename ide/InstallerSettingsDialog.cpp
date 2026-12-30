#include "InstallerSettingsDialog.h"

#include <build/installer.h>

#include <newui/bundle.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    InstallerSettingsDialog::InstallerSettingsDialog(const build::InstallerConfig& config, std::filesystem::path folder, std::string place, bool exists)
        : folder_(std::move(folder)), place_(std::move(place)), exists_(exists)
    {
        setName("installersettings");
        newui::Bundle::instance().loadDialog(*this);
        id_ = rootView().findView<newui::TextField>("installerId");
        name_ = rootView().findView<newui::TextField>("installerName");
        publisher_ = rootView().findView<newui::TextField>("installerPublisher");
        version_ = rootView().findView<newui::TextField>("installerVersion");
        scope_ = rootView().findView<newui::DropDownList>("installerScope");
        icon_ = rootView().findView<newui::TextField>("installerIcon");
        program_ = rootView().findView<newui::TextField>("installerProgram");
        extension_ = rootView().findView<newui::TextField>("installerExtension");
        typeName_ = rootView().findView<newui::TextField>("installerTypeName");
        file_ = rootView().findView<newui::TextField>("installerFile");
        hint_ = rootView().findView<newui::Label>("installerHint");
        save_ = rootView().findView<newui::Button>("installerSave");
        auto* cancel = rootView().findView<newui::Button>("installerCancel");
        if (id_ == nullptr || name_ == nullptr || publisher_ == nullptr || version_ == nullptr || scope_ == nullptr || icon_ == nullptr ||
            program_ == nullptr || extension_ == nullptr || typeName_ == nullptr || file_ == nullptr || hint_ == nullptr || save_ == nullptr || cancel == nullptr)
        {
            throw std::runtime_error("InstallerSettingsDialog::InstallerSettingsDialog: installersettings.newui lacks a control");
        }

        auto* scopes = new newui::StringListModel();
        scopes->addItem("Only the person who installs it");
        scopes->addItem("Everyone on the PC (needs an administrator)");
        scope_->setModel(scopes);   // adopted
        const build::InstallerSettings& s = config.settings;
        scope_->setSelectedIndex(s.everyone ? 1 : 0);
        const std::pair<newui::TextField*, const std::string*> fields[] = {
            {id_, &s.id}, {name_, &s.name}, {publisher_, &s.publisher}, {version_, &s.version}, {icon_, &s.icon},
            {program_, &s.program}, {extension_, &s.extension}, {typeName_, &s.typeName}, {file_, &place_}};
        for (const auto& [field, value] : fields)
        {
            field->setText(newui::utf8ToUtf16(*value));
            field->model().onChanged.add([this](newui::Model&) {
                refresh();
                return newui::SyncReturn::Handled;
            });
            field->onReturnPressed.add([this](newui::TextField&) {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        id_->setEnabled(!config.hasId);
        program_->setEnabled(!config.ownShortcuts);
        extension_->setEnabled(!config.ownFileTypes);
        typeName_->setEnabled(!config.ownFileTypes);
        note_ = config.hasId ? "The ID can't change: Windows finds the installed version by it, so upgrades would stop working."
                             : "Choose the ID for good: Windows finds the installed version by it.";
        if (config.ownShortcuts || config.ownFileTypes)
        {
            note_ += " Shortcuts or file types that installer.json5 describes in more detail are edited there.";
        }

        save_->onClick.add([this](newui::Control&) {
            accept();
            return newui::SyncReturn::Handled;
        });
        cancel->onClick.add([this](newui::Control&) {
            close(newui::DialogResult::Cancel);
            return newui::SyncReturn::Handled;
        });
        rootView().setFocusedSubView(config.hasId ? name_ : id_);
        refresh();
    }

    build::InstallerSettings InstallerSettingsDialog::read() const
    {
        const auto text = [](const newui::TextField& field) {
            const std::string typed = newui::utf16ToUtf8(field.text());
            const std::size_t start = typed.find_first_not_of(" \t");
            return start == std::string::npos ? std::string() : typed.substr(start, typed.find_last_not_of(" \t") - start + 1);
        };
        build::InstallerSettings s;
        s.id = text(*id_);
        s.name = text(*name_);
        s.publisher = text(*publisher_);
        s.version = text(*version_);
        s.everyone = scope_->selectedIndex().value_or(0) == 1;
        s.icon = text(*icon_);
        s.program = text(*program_);
        s.extension = text(*extension_);
        s.typeName = text(*typeName_);
        return s;
    }

    std::string InstallerSettingsDialog::typedPlace() const
    {
        const std::string typed = newui::utf16ToUtf8(file_->text());
        const std::size_t start = typed.find_first_not_of(" \t");
        const std::string place = start == std::string::npos ? std::string() : typed.substr(start, typed.find_last_not_of(" \t") - start + 1);
        return std::filesystem::u8path(place).lexically_normal().generic_u8string();
    }

    bool InstallerSettingsDialog::isOtherFile(const std::string& place) const
    {
        std::error_code ec;
        const std::filesystem::path file = folder_ / std::filesystem::u8path(place);
        return place != place_ && std::filesystem::is_regular_file(file, ec) &&
               !(exists_ && std::filesystem::equivalent(file, folder_ / std::filesystem::u8path(place_), ec));
    }

    std::string InstallerSettingsDialog::problem() const
    {
        const std::string place = typedPlace();
        std::string wrong = build::checkInstallerPlace(folder_, place);
        if (!wrong.empty() || isOtherFile(place))
        {
            return wrong;
        }
        if (exists_ && place != place_)
        {
            return "there is no " + place + ": move " + place_ + " there first, then name it here";
        }
        return build::checkInstallerSettings(read());
    }

    void InstallerSettingsDialog::refresh()
    {
        const std::string wrong = problem();
        save_->setEnabled(wrong.empty());
        const std::string place = typedPlace();
        hint_->setText(!wrong.empty() ? "! " + wrong : isOtherFile(place) ? "Save uses " + place + " from now on, and shows its settings." : note_);
    }

    void InstallerSettingsDialog::accept()
    {
        if (!problem().empty())
        {
            return;   // the hint says why
        }
        result_ = read();   // captured now, while the controls still exist
        place_ = typedPlace();
        close(newui::DialogResult::Ok);
    }
}
