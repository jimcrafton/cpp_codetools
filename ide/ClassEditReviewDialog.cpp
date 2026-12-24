#include "ClassEditReviewDialog.h"

#include <claudepanel/text_diff.h>

#include <newui/bundle.h>
#include <newui/fontmanager.h>
#include <newui/models.h>
#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    ClassEditReviewDialog::ClassEditReviewDialog()
    {
        setName("classeditreview");
        newui::Bundle::instance().loadDialog(*this);
        title_ = rootView().findView<newui::Label>("reviewTitle");
        list_ = rootView().findView<newui::ListView>("reviewFiles");
        diff_ = rootView().findView<newui::TextControl>("reviewDiff");
        if (diff_ != nullptr)
        {
            diff_->setFont(newui::FontManager::monospaceFont(12.0f));
        }
        if (list_ != nullptr)
        {
            list_->setModel(new newui::StringListModel());   // adopted
            list_->onSelectionChanged.add([this](newui::ListView&) {
                showSelected();
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* open = rootView().findView<newui::Button>("reviewOpen"))
        {
            open->onClick.add([this](newui::Control&) {
                const std::optional<std::size_t> at = list_ != nullptr ? list_->selectedIndex() : std::nullopt;
                if (at && *at < files_.size())
                {
                    chosen_ = files_[*at].path;
                    close(newui::DialogResult::Ok);
                }
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* done = rootView().findView<newui::Button>("reviewClose"))
        {
            done->onClick.add([this](newui::Control&) {
                close(newui::DialogResult::Cancel);
                return newui::SyncReturn::Handled;
            });
        }
    }

    void ClassEditReviewDialog::setFiles(const std::string& title, std::vector<File> files)
    {
        files_ = std::move(files);
        if (title_ != nullptr)
        {
            title_->setText(title);
        }
        auto* model = list_ != nullptr ? dynamic_cast<newui::StringListModel*>(list_->model()) : nullptr;
        if (model == nullptr)
        {
            return;
        }
        model->clear();
        for (const File& file : files_)
        {
            const std::vector<claudepanel::TextDiff::Line> lines = claudepanel::TextDiff::hunks(file.before, file.after);
            const std::size_t added = claudepanel::TextDiff::count(lines, claudepanel::TextDiff::Line::Kind::Added);
            const std::size_t removed = claudepanel::TextDiff::count(lines, claudepanel::TextDiff::Line::Kind::Removed);
            model->addItem(std::filesystem::path(file.path).filename().u8string() + "  +" + std::to_string(added) + " -" +
                           std::to_string(removed));
        }
        if (!files_.empty())
        {
            list_->setSelectedIndex(0);
            showSelected();
        }
    }

    std::wstring ClassEditReviewDialog::diffText(const std::wstring& before, const std::wstring& after)
    {
        using Kind = claudepanel::TextDiff::Line::Kind;
        std::wstring out;
        for (const claudepanel::TextDiff::Line& line : claudepanel::TextDiff::hunks(before, after))
        {
            switch (line.kind)
            {
            case Kind::Gap:
                out += L"@@ line " + std::to_wstring(line.newLine) + L"\n";
                break;
            case Kind::Added:
                out += L"+ " + line.text + L"\n";
                break;
            case Kind::Removed:
                out += L"- " + line.text + L"\n";
                break;
            default:
                out += L"  " + line.text + L"\n";
                break;
            }
        }
        return out;
    }

    void ClassEditReviewDialog::showSelected()
    {
        const std::optional<std::size_t> at = list_ != nullptr ? list_->selectedIndex() : std::nullopt;
        if (diff_ == nullptr || !at || *at >= files_.size())
        {
            return;
        }
        diff_->controller().inputTraits().setReadOnly(false);
        diff_->setText(newui::fromWide(files_[*at].path + L"\n\n" + diffText(files_[*at].before, files_[*at].after)));
        diff_->controller().inputTraits().setReadOnly(true);   // a view of the diff, not an editor
    }
}
