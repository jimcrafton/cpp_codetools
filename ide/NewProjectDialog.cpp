#include "NewProjectDialog.h"

#include <newui/bundle.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    NewProjectDialog::NewProjectDialog(std::vector<ProjectTemplate> templates, const std::filesystem::path& location)
        : templates_(std::move(templates))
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
        hint_ = rootView().findView<newui::Label>("newProjectHint");
        create_ = rootView().findView<newui::Button>("newProjectCreate");
        auto* browseButton = rootView().findView<newui::Button>("newProjectBrowse");
        auto* cancel = rootView().findView<newui::Button>("newProjectCancel");
        if (template_ == nullptr || name_ == nullptr || location_ == nullptr || optionRow_ == nullptr || option_ == nullptr || optionLabel_ == nullptr ||
            hint_ == nullptr || create_ == nullptr || browseButton == nullptr || cancel == nullptr)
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
        location_->setText(std::filesystem::path(location).make_preferred().wstring());

        for (newui::TextField* field : {name_, location_})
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
            refresh();
            return newui::SyncReturn::Handled;
        });
        option_->onCheckedChanged.add([this](newui::Toggle&) {
            refresh();
            return newui::SyncReturn::Handled;
        });
        browseButton->onClick.add([this](newui::Control&) {
            browse();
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
        refresh();
    }

    const ProjectTemplate& NewProjectDialog::chosen() const
    {
        return templates_.at(template_->selectedIndex().value_or(0));
    }

    NewProjectRequest NewProjectDialog::read() const
    {
        NewProjectRequest request;
        request.name = newui::wideToUtf8(name_->text());
        request.location = std::filesystem::path(location_->text());
        request.option = !chosen().option.id.empty() && option_->isChecked();
        return request;
    }

    void NewProjectDialog::refresh()
    {
        const ProjectTemplate& from = chosen();
        optionRow_->setVisible(!from.option.id.empty());
        optionLabel_->setText(from.option.label);
        const NewProjectRequest request = read();
        const std::string problem = checkNewProject(from, request);
        create_->setEnabled(problem.empty());
        const std::string says = problem.empty() ? "Creates " + request.folder().u8string() + ", configures it and opens it."
                               : request.name.empty() ? problem : "! " + problem;
        hint_->setText(from.description + "\n" + says);
    }

    void NewProjectDialog::browse()
    {
        newui::FileDialogOptions options;
        options.title = "Location of the new project's folder";
        options.initialDirectory = newui::wideToUtf8(location_->text());
        std::string selected;
        if (newui::Dialog::showBrowseForFolder(frameHandle(), options, selected))
        {
            location_->setText(newui::utf8ToWide(selected));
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
