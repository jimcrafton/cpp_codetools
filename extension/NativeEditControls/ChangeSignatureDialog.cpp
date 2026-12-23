#include "ChangeSignatureDialog.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/models.h>
#include <newui/utils.h>

#include <stdexcept>

namespace CodeToolsVsix
{
    namespace
    {
        std::string trimmedText(const std::string& text)
        {
            std::size_t begin = 0;
            std::size_t end = text.size();
            while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
                ++begin;
            }
            while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
                --end;
            }
            return text.substr(begin, end - begin);
        }
    }

    MemberEditParameter ChangeSignatureDialog::split(const std::string& parameter, int from)
    {
        MemberEditParameter row;
        row.from = from;
        int depth = 0;
        for (std::size_t i = 0; i < parameter.size(); ++i) {
            const char c = parameter[i];
            if (c == '(' || c == '<' || c == '[' || c == '{') {
                ++depth;
            } else if (c == ')' || c == '>' || c == ']' || c == '}') {
                --depth;
            } else if (c == '=' && depth == 0 && (i + 1 >= parameter.size() || parameter[i + 1] != '=')) {
                row.declaration = trimmedText(parameter.substr(0, i));
                row.defaultValue = trimmedText(parameter.substr(i + 1));
                return row;
            }
        }
        row.declaration = trimmedText(parameter);
        return row;
    }

    std::string ChangeSignatureDialog::rowText(const MemberEditParameter& row)
    {
        std::string text = row.declaration.empty() ? std::string("(new parameter)") : row.declaration;
        if (!row.defaultValue.empty()) {
            text += " = " + row.defaultValue;
        }
        if (row.from < 0) {
            text += row.valueAtCalls.empty() ? "    [new]" : "    [new: calls pass " + row.valueAtCalls + "]";
        }
        return text;
    }

    ChangeSignatureDialog::ChangeSignatureDialog(const std::string& methodName, const std::vector<std::string>& parameters)
        : methodName_(methodName)
    {
        setName("changesignature");
        newui::Bundle::instance().loadDialog(*this);
        list_ = rootView().findView<newui::ListView>("parameterList");
        declaration_ = rootView().findView<newui::TextField>("declarationInput");
        defaultValue_ = rootView().findView<newui::TextField>("defaultInput");
        valueAtCalls_ = rootView().findView<newui::TextField>("callValueInput");
        remove_ = rootView().findView<newui::Button>("removeButton");
        up_ = rootView().findView<newui::Button>("upButton");
        down_ = rootView().findView<newui::Button>("downButton");
        preview_ = rootView().findView<newui::Label>("previewLabel");
        auto* add = rootView().findView<newui::Button>("addButton");
        auto* ok = rootView().findView<newui::Button>("okButton");
        auto* cancel = rootView().findView<newui::Button>("cancelButton");
        auto* title = rootView().findView<newui::Label>("titleLabel");
        if (list_ == nullptr || declaration_ == nullptr || defaultValue_ == nullptr || valueAtCalls_ == nullptr || remove_ == nullptr ||
            up_ == nullptr || down_ == nullptr || preview_ == nullptr || add == nullptr || ok == nullptr || cancel == nullptr || title == nullptr) {
            throw std::runtime_error("ChangeSignatureDialog: changesignature.newui is missing a view");
        }
        title->setText("The parameters of " + methodName + ". A new one needs a default value or a value every call passes.");
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            rows_.push_back(split(parameters[i], static_cast<int>(i)));
        }
        list_->setModel(new newui::StringListModel());   // adopted
        list_->onSelectionChanged.add([this](newui::ListView&) {
            loadSelected();
            return newui::SyncReturn::Handled;
        });
        for (newui::TextField* field : { declaration_, defaultValue_, valueAtCalls_ }) {
            field->model().onChanged.add([this](newui::Model&) {
                storeField();
                return newui::SyncReturn::Handled;
            });
        }
        add->onClick.add([this](newui::Control&) {
            MemberEditParameter row;
            row.from = -1;
            rows_.push_back(row);
            refreshList();
            list_->setSelectedIndex(rows_.size() - 1);
            return newui::SyncReturn::Handled;
        });
        remove_->onClick.add([this](newui::Control&) {
            const std::optional<std::size_t> at = list_->selectedIndex();
            if (at.has_value() && *at < rows_.size()) {
                rows_.erase(rows_.begin() + static_cast<std::ptrdiff_t>(*at));
                refreshList();
                if (!rows_.empty()) {
                    list_->setSelectedIndex(*at < rows_.size() ? *at : rows_.size() - 1);
                }
            }
            return newui::SyncReturn::Handled;
        });
        up_->onClick.add([this](newui::Control&) {
            move(-1);
            return newui::SyncReturn::Handled;
        });
        down_->onClick.add([this](newui::Control&) {
            move(1);
            return newui::SyncReturn::Handled;
        });
        ok->onClick.add([this](newui::Control&) {
            close(newui::DialogResult::Ok);
            return newui::SyncReturn::Handled;
        });
        cancel->onClick.add([this](newui::Control&) {
            close(newui::DialogResult::Cancel);
            return newui::SyncReturn::Handled;
        });
        refreshList();
        if (!rows_.empty()) {
            list_->setSelectedIndex(0);
        } else {
            loadSelected();
        }
    }

    void ChangeSignatureDialog::refreshList()
    {
        auto* model = dynamic_cast<newui::StringListModel*>(list_->model());
        const std::optional<std::size_t> selected = list_->selectedIndex();
        list_->clearSelection();
        model->clear();
        for (const MemberEditParameter& row : rows_) {
            model->addItem(rowText(row));
        }
        if (selected.has_value() && *selected < rows_.size()) {
            loading_ = true;   // the fields already show this row
            list_->setSelectedIndex(*selected);
            loading_ = false;
        }
        loadSelected();
    }

    void ChangeSignatureDialog::loadSelected()
    {
        if (loading_) {
            return;
        }
        const std::optional<std::size_t> at = list_->selectedIndex();
        const bool has = at.has_value() && *at < rows_.size();
        loading_ = true;
        declaration_->setText(newui::utf8ToUtf16(has ? rows_[*at].declaration : std::string()));
        defaultValue_->setText(newui::utf8ToUtf16(has ? rows_[*at].defaultValue : std::string()));
        valueAtCalls_->setText(newui::utf8ToUtf16(has ? rows_[*at].valueAtCalls : std::string()));
        loading_ = false;
        declaration_->setEnabled(has);
        defaultValue_->setEnabled(has);
        valueAtCalls_->setEnabled(has && rows_[*at].from < 0);   // calls already pass an old one
        remove_->setEnabled(has);
        up_->setEnabled(has && *at > 0);
        down_->setEnabled(has && *at + 1 < rows_.size());
        refreshPreview();
    }

    void ChangeSignatureDialog::storeField()
    {
        const std::optional<std::size_t> at = list_->selectedIndex();
        if (loading_ || !at.has_value() || *at >= rows_.size()) {
            return;
        }
        MemberEditParameter& row = rows_[*at];
        row.declaration = trimmedText(newui::utf16ToUtf8(declaration_->text()));
        row.defaultValue = trimmedText(newui::utf16ToUtf8(defaultValue_->text()));
        row.valueAtCalls = row.from < 0 ? trimmedText(newui::utf16ToUtf8(valueAtCalls_->text())) : std::string();
        list_->model()->setValue(rowText(row), *at);
        refreshPreview();
    }

    void ChangeSignatureDialog::refreshPreview()
    {
        std::string text = methodName_ + "(";
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            text += (i == 0 ? "" : ", ") + rows_[i].declaration + (rows_[i].defaultValue.empty() ? "" : " = " + rows_[i].defaultValue);
        }
        preview_->setText(text + ")");
    }

    void ChangeSignatureDialog::move(int step)
    {
        const std::optional<std::size_t> at = list_->selectedIndex();
        if (!at.has_value() || *at >= rows_.size()) {
            return;
        }
        const std::size_t to = step < 0 ? *at - 1 : *at + 1;
        if ((step < 0 && *at == 0) || to >= rows_.size()) {
            return;
        }
        std::swap(rows_[*at], rows_[to]);
        list_->clearSelection();
        refreshList();
        list_->setSelectedIndex(to);
    }
}
