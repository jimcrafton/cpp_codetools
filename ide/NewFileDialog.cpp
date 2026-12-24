#include "NewFileDialog.h"

#include <CMakeEditService.h>

#include <newui/bundle.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    NewFileDialog::NewFileDialog()
    {
        setName("newfile");
        newui::Bundle::instance().loadDialog(*this);
        name_ = rootView().findView<newui::TextField>("newFileName");
        kind_ = rootView().findView<newui::DropDownList>("newFileKind");
        folder_ = rootView().findView<newui::TextField>("newFileFolder");
        targetLabel_ = rootView().findView<newui::Label>("newFileTargetLabel");
        target_ = rootView().findView<newui::DropDownList>("newFileTarget");
        hint_ = rootView().findView<newui::Label>("newFileHint");
        create_ = rootView().findView<newui::Button>("newFileCreate");
        auto* browseButton = rootView().findView<newui::Button>("newFileBrowse");
        auto* cancel = rootView().findView<newui::Button>("newFileCancel");
        if (name_ == nullptr || kind_ == nullptr || folder_ == nullptr || targetLabel_ == nullptr || target_ == nullptr || hint_ == nullptr ||
            create_ == nullptr || browseButton == nullptr || cancel == nullptr)
        {
            throw std::runtime_error("NewFileDialog::NewFileDialog: newfile.newui lacks a control");
        }

        auto* kinds = new newui::StringListModel();
        for (const NewFileKindInfo& info : newFileKinds())
        {
            kinds->addItem(info.label);
        }
        kind_->setModel(kinds);   // adopted
        kind_->setSelectedIndex(0);
        targets_ = new newui::StringListModel();
        target_->setModel(targets_);   // adopted

        for (newui::TextField* field : {name_, folder_})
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
        for (newui::DropDownList* list : {kind_, target_})
        {
            list->onSelectionChanged.add([this](newui::DropDownList&) {
                refresh();
                return newui::SyncReturn::Handled;
            });
        }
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
    }

    void NewFileDialog::setContext(const std::filesystem::path& folder, const std::filesystem::path& project,
                                   std::shared_ptr<const cmakemodel::Model> cmake)
    {
        project_ = project;
        cmake_ = std::move(cmake);
        folder_->setText(newui::fromWide(std::filesystem::path(folder).make_preferred().wstring()));
        refresh();
    }

    NewFileRequest NewFileDialog::read() const
    {
        NewFileRequest request;
        request.kind = newFileKinds().at(kind_->selectedIndex().value_or(0)).kind;
        request.name = newui::utf16ToUtf8(name_->text());
        request.folder = std::filesystem::path(folder_->text());
        const std::size_t target = target_->selectedIndex().value_or(0);
        if (target > 0 && target < targets_->size() && !sourceOf(request).empty())
        {
            request.target = targets_->items()[target];
        }
        return request;
    }

    void NewFileDialog::refreshTargets()
    {
        const std::filesystem::path folder(folder_->text());
        if (cmake_ == nullptr || (folder == targetsFolder_ && targets_->size() > 0))
        {
            return;
        }
        targetsFolder_ = folder;
        const TargetChoice choice = targetsFor(*cmake_, folder);
        updating_ = true;
        target_->setSelectedIndex(std::nullopt);
        targets_->clear();
        targets_->addItem("Don't add to a target");
        for (const std::string& name : choice.targets)
        {
            targets_->addItem(name);
        }
        target_->setSelectedIndex(choice.suggested ? *choice.suggested + 1 : 0);
        updating_ = false;
    }

    void NewFileDialog::refresh()
    {
        if (updating_)
        {
            return;
        }
        refreshTargets();
        const NewFileRequest request = read();
        const bool offered = !sourceOf(request).empty() && targets_->size() > 1;
        targetLabel_->setVisible(offered);
        target_->setVisible(offered);

        const std::string problem = checkNewFile(request, project_);
        create_->setEnabled(problem.empty());
        if (!problem.empty())
        {
            showHint(request.name.empty() ? problem : "! " + problem);
            return;
        }
        std::string made;
        for (const NewFileText& file : newFiles(request))
        {
            made += (made.empty() ? "Creates " : " and ") + file.path.filename().u8string();
        }
        if (!request.target.empty())
        {
            made += ", and adds " + sourceOf(request).filename().u8string() + " to " + request.target;
        }
        showHint(made + ".");
    }

    void NewFileDialog::showHint(const std::string& text)
    {
        hint_->setText(text);
    }

    void NewFileDialog::browse()
    {
        newui::FileDialogOptions options;
        options.title = "Folder for the new file";
        options.initialDirectory = newui::utf16ToUtf8(folder_->text());
        std::string selected;
        if (newui::Dialog::showBrowseForFolder(frameHandle(), options, selected))
        {
            folder_->setText(newui::utf8ToUtf16(selected));
        }
    }

    void NewFileDialog::accept()
    {
        refresh();
        const NewFileRequest request = read();
        if (!checkNewFile(request, project_).empty())
        {
            return;   // the hint says why
        }
        if (!request.target.empty())
        {
            CodeToolsVsix::CMakeEditRequest edit;
            edit.target = request.target;
            edit.item = sourceOf(request).u8string();
            const CodeToolsVsix::CMakeEditOutcome plan = CodeToolsVsix::CMakeEditService(CodeToolsVsix::documentEditService()).plan(*cmake_, edit);
            if (plan.status == cmakemodel::EditStatus::Refused)
            {
                showHint("! Can't add to " + request.target + ": " + plan.reason);
                return;
            }
        }
        result_ = request;   // captured now, while the controls still exist
        close(newui::DialogResult::Ok);
    }
}
