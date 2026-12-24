#include "ClaudeLogView.h"

#include <newui/controls.h>
#include <newui/subview.h>
#include <newui/utils.h>

#include <algorithm>

namespace codetools
{
    namespace
    {
        // Read-only vetoes model edits too: lifted for the replace.
        void replaceText(newui::TextControl& control, const std::string& text)
        {
            control.inputTraits().setReadOnly(false);
            control.model().clear();
            control.model().insert(0, newui::utf8ToUtf16(text));
            control.inputTraits().setReadOnly(true);
        }
    }

    // ---- ClaudeLogTableModel ----

    void ClaudeLogTableModel::set(std::vector<std::uint64_t> numbers)
    {
        rows_ = std::move(numbers);
        onChanged(*this);
    }

    const claudepanel::MessageLog::Entry* ClaudeLogTableModel::entry(std::size_t row) const
    {
        return row < rows_.size() ? log_.find(rows_[row]) : nullptr;
    }

    std::string ClaudeLogTableModel::columnTitle(std::size_t column) const
    {
        static const char* const titles[kColumns] = {"#", "Time", "Source", "Kind", "Summary"};
        return column < kColumns ? titles[column] : "";
    }

    std::any ClaudeLogTableModel::value(const std::any& key)
    {
        const auto* cell = std::any_cast<std::pair<std::size_t, std::size_t>>(&key);
        const claudepanel::MessageLog::Entry* e = cell != nullptr ? entry(cell->first) : nullptr;
        if (e == nullptr)
        {
            return std::any();
        }
        switch (cell->second)
        {
        case 0: return std::to_string(e->number);
        case 1: return claudepanel::MessageLog::timeText(e->time);
        case 2: return std::string(claudepanel::MessageLog::sourceName(e->source));
        case 3: return e->kind;
        case 4: return e->summary;
        }
        return std::any();
    }

    // ---- ClaudeLogView ----

    ClaudeLogView::ClaudeLogView(newui::SubView& body, claudepanel::MessageLog& log) : log_(log)
    {
        for (std::size_t i = 0; i < toggles_.size(); ++i)
        {
            toggles_[i] = body.findView<newui::Button>(kToggleNames[i]);
            if (toggles_[i] == nullptr)
            {
                continue;
            }
            filter_.shown[i] = toggles_[i]->isChecked();
            toggles_[i]->onCheckedChanged.add([this, i](newui::Button& toggle) {
                filter_.shown[i] = toggle.isChecked();
                refresh();
                return newui::SyncReturn::Handled;
            });
        }
        filterField_ = body.findView<newui::TextField>("claudeLogFilter");
        if (filterField_ != nullptr)
        {
            filterField_->model().onChanged.add([this](newui::Model&) {
                filter_.text = newui::utf16ToUtf8(filterField_->text());
                refresh();
                return newui::SyncReturn::Handled;
            });
        }
        if (auto* clear = body.findView<newui::Button>("claudeLogClearButton"))
        {
            clear->onClick.add([this](newui::Control&) {
                log_.clear();
                refresh();
                return newui::SyncReturn::Handled;
            });
        }
        count_ = body.findView<newui::Label>("claudeLogCount");
        detail_ = body.findView<newui::TextControl>("claudeLogDetail");
        if (auto* scroll = body.findView<newui::ScrollView>("claudeLogTableScroll"))
        {
            scroll->vBar()->useFluentStyle(true);
            scroll->hBar()->useFluentStyle(true);
        }
        if (auto* scroll = body.findView<newui::ScrollView>("claudeLogDetailScroll"))
        {
            scroll->vBar()->useFluentStyle(true);
            scroll->hBar()->useFluentStyle(true);
        }
        table_ = body.findView<newui::TableView>("claudeLogTable");
        if (table_ != nullptr)
        {
            model_ = new ClaudeLogTableModel(log_);
            table_->setModel(model_);
            for (std::size_t c = 0; c < ClaudeLogTableModel::kColumns; ++c)
            {
                table_->controller().setColumnWidth(c, ClaudeLogTableModel::kColumnWidths[c]);
            }
            table_->onSelectionChanged.add([this](newui::TableView&) {
                if (!refreshing_)
                {
                    showDetail();
                }
                return newui::SyncReturn::Handled;
            });
        }
        refresh();
    }

    void ClaudeLogView::refresh()
    {
        if (table_ == nullptr || model_ == nullptr)
        {
            return;
        }
        refreshing_ = true;
        const bool selected = table_->hasActiveCell() && table_->activeRow() < model_->rowCount();
        const std::size_t row = selected ? table_->activeRow() : 0;
        const std::uint64_t selectedNumber = selected ? model_->rows()[row] : 0;
        // Following: nothing picked, or the newest is.
        const bool follow = !selected || row + 1 == model_->rowCount();

        std::vector<std::uint64_t> numbers;
        for (const claudepanel::MessageLog::Entry* e : log_.filtered(filter_))
        {
            numbers.push_back(e->number);
        }
        model_->set(std::move(numbers));
        const std::size_t rows = model_->rowCount();

        if (count_ != nullptr)
        {
            std::string text = log_.entries().empty() ? std::string("Nothing logged yet")
                                                      : std::to_string(rows) + " of " +
                                                            std::to_string(log_.entries().size()) + " shown";
            if (log_.dropped() > 0)
            {
                text += "; " + std::to_string(log_.dropped()) + " oldest let go";
            }
            count_->setText(text);
        }

        if (rows == 0)
        {
            table_->clearSelection();
        }
        else if (selected && follow)
        {
            table_->setActiveCell(rows - 1, table_->activeColumn());
        }
        else if (!selected)
        {
            table_->scrollCellIntoView(rows - 1, 0);
        }
        else
        {
            const auto& all = model_->rows();
            const auto at = std::lower_bound(all.begin(), all.end(), selectedNumber);
            if (at != all.end() && *at == selectedNumber)
            {
                const std::size_t now = static_cast<std::size_t>(at - all.begin());
                if (now != row)
                {
                    table_->setActiveCell(now, table_->activeColumn());
                }
            }
            else
            {
                table_->clearSelection();
            }
        }
        refreshing_ = false;
        showDetail();
    }

    void ClaudeLogView::showDetail()
    {
        if (detail_ == nullptr || table_ == nullptr || model_ == nullptr)
        {
            return;
        }
        const claudepanel::MessageLog::Entry* e =
            table_->hasActiveCell() ? model_->entry(table_->activeRow()) : nullptr;
        const std::uint64_t number = e != nullptr ? e->number : 0;
        if (number == shownNumber_ && (number != 0 || !detail_->model().text().empty()))
        {
            return;   // unchanged: keep its scroll position
        }
        shownNumber_ = number;
        if (e == nullptr)
        {
            replaceText(*detail_, "Select an entry to see the whole message.");
            return;
        }
        replaceText(*detail_, "#" + std::to_string(e->number) + "  " + claudepanel::MessageLog::timeText(e->time) + "  " +
                                  claudepanel::MessageLog::sourceName(e->source) + "  " + e->kind + "\n\n" + e->detail);
    }
}
