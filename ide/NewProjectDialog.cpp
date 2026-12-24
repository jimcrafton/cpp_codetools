#include "NewProjectDialog.h"

#include <newui/bundle.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    NewProjectDialog::NewProjectDialog(std::vector<ProjectTemplate> templates, const std::filesystem::path& location,
                                       std::map<std::string, std::filesystem::path> named)
        : templates_(std::move(templates)), named_(std::move(named))
    {
        if (templates_.empty())
        {
            throw std::runtime_error("NewProjectDialog::NewProjectDialog: no templates");
        }
        setName("newproject");
        newui::Bundle::instance().loadDialog(*this);
        template_ = rootView().findView<newui::DropDownList>("newProjectTemplate");
        name_ = rootView().findView<newui::TextField>("newProjectName");
        location_ = rootView().findView<newui::TextField>("newProjectLocation");
        optionRow_ = rootView().findView<newui::SubView>("newProjectOptionRow");
        option_ = rootView().findView<newui::Toggle>("newProjectOption");
        optionLabel_ = rootView().findView<newui::Label>("newProjectOptionLabel");
        localLabel_ = rootView().findView<newui::Label>("newProjectLocalLabel");
        localRow_ = rootView().findView<newui::SubView>("newProjectLocalRow");
        local_ = rootView().findView<newui::TextField>("newProjectLocal");
        hint_ = rootView().findView<newui::Label>("newProjectHint");
        auto* browseLocal = rootView().findView<newui::Button>("newProjectLocalBrowse");
        create_ = rootView().findView<newui::Button>("newProjectCreate");
        auto* browseButton = rootView().findView<newui::Button>("newProjectBrowse");
        auto* cancel = rootView().findView<newui::Button>("newProjectCancel");
        if (template_ == nullptr || name_ == nullptr || location_ == nullptr || optionRow_ == nullptr || option_ == nullptr || optionLabel_ == nullptr ||
            localLabel_ == nullptr || localRow_ == nullptr || local_ == nullptr || browseLocal == nullptr || hint_ == nullptr || create_ == nullptr || browseButton == nullptr || cancel == nullptr)
        {
            throw std::runtime_error("NewProjectDialog::NewProjectDialog: newproject.newui lacks a control");
        }

        auto* names = new newui::StringListModel();
        for (const ProjectTemplate& t : templates_)
        {
            names->addItem(t.name);
        }
        template_->setModel(names);   // adopted
        template_->setSelectedIndex(0);
        location_->setText(newui::fromWide(std::filesystem::path(location).make_preferred().wstring()));

        for (newui::TextField* field : {name_, location_, local_})
        {
            field->model().onChanged.add([this](newui::Model&) {
                refresh();
                return newui::SyncReturn::Handled;
            });
            field->onReturnPressed.add([this](newui::TextField&) {
                accept();
                return newui::SyncReturn::Handled;
            });
        }
        template_->onSelectionChanged.add([this](newui::DropDownList&) {
            showTemplate();
            return newui::SyncReturn::Handled;
        });
        option_->onCheckedChanged.add([this](newui::Toggle&) {
            refresh();
            return newui::SyncReturn::Handled;
        });
        browseButton->onClick.add([this](newui::Control&) {
            browse(*location_, "Location of the new project's folder");
            return newui::SyncReturn::Handled;
        });
        browseLocal->onClick.add([this](newui::Control&) {
            browse(*local_, "Folder of your own to use");
            return newui::SyncReturn::Handled;
        });
        create_->onClick.add([this](newui::Control&) {
            accept();
            return newui::SyncReturn::Handled;
        });
        cancel->onClick.add([this](newui::Control&) {
            close(newui::DialogResult::Cancel);
            return newui::SyncReturn::Handled;
        });
        rootView().setFocusedSubView(name_);
        showTemplate();
    }

    void NewProjectDialog::showTemplate()
    {
        const ProjectTemplate& from = chosen();
        optionRow_->setVisible(!from.option.id.empty());
        optionLabel_->setText(from.option.label);
        const bool local = !from.local.label.empty();
        localLabel_->setVisible(local);
        localLabel_->setText(from.local.label);
        localRow_->setVisible(local);
        const auto known = local ? named_.find(from.local.name) : named_.end();
        local_->setText(known != named_.end() ? newui::fromWide(known->second.wstring()) : std::u16string());
        refresh();
    }

    const ProjectTemplate& NewProjectDialog::chosen() const
    {
        return templates_.at(template_->selectedIndex().value_or(0));
    }

    NewProjectRequest NewProjectDialog::read() const
    {
        NewProjectRequest request;
        request.name = newui::utf16ToUtf8(name_->text());
        request.location = std::filesystem::path(location_->text());
        request.option = !chosen().option.id.empty() && option_->isChecked();
        if (!chosen().local.label.empty())
        {
            request.local = std::filesystem::path(local_->text());
        }
        return request;
    }

    void NewProjectDialog::refresh()
    {
        const ProjectTemplate& from = chosen();
        const NewProjectRequest request = read();
        const std::string problem = checkNewProject(from, request);
        create_->setEnabled(problem.empty());
        const std::string says = problem.empty() ? "Creates " + request.folder().u8string() + ", configures it and opens it."
                               : request.name.empty() ? problem : "! " + problem;
        hint_->setText(from.description + "\n" + says);
    }

    void NewProjectDialog::browse(newui::TextField& field, const std::string& title)
    {
        newui::FileDialogOptions options;
        options.title = title;
        options.initialDirectory = newui::utf16ToUtf8(field.text());
        std::string selected;
        if (newui::Dialog::showBrowseForFolder(frameHandle(), options, selected))
        {
            field.setText(newui::utf8ToUtf16(selected));
        }
    }

    void NewProjectDialog::accept()
    {
        refresh();
        const NewProjectRequest request = read();
        if (!checkNewProject(chosen(), request).empty())
        {
            return;   // the hint says why
        }
        result_ = Result{chosen(), request};   // captured now, while the controls still exist
        close(newui::DialogResult::Ok);
    }
}
