#include "ChangesPanel.h"

#include "GitModel.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <stdexcept>
#include <utility>

namespace codetools
{
    namespace
    {
        constexpr float kLetterWidth = 26.0f;
        constexpr float kMergeText = 28.0f;   // heights: the text alone,
        constexpr float kMergeRow = 54.0f;    // and with the button below

        std::string nameOf(const std::string& file)
        {
            const std::size_t end = !file.empty() && file.back() == '/' ? file.size() - 1 : file.size();   // a folder: another repository
            const std::size_t slash = file.rfind('/', end == 0 ? 0 : end - 1);
            return slash == std::string::npos ? file : file.substr(slash + 1);
        }

        std::string folderOf(const std::string& file)
        {
            return file.substr(0, file.size() - nameOf(file).size());
        }

        std::string conflictsText(std::size_t count)
        {
            return std::to_string(count) + (count == 1 ? " conflict" : " conflicts");
        }

        double advanceOf(const BLFont& font, const std::string& text)
        {
            BLGlyphBuffer glyphs;
            glyphs.set_utf8_text(text.data(), text.size());
            font.shape(glyphs);
            BLTextMetrics metrics;
            font.get_text_metrics(glyphs, metrics);
            return metrics.advance.x;
        }
    }

    std::string ChangeRow::text() const
    {
        if (!heading.empty())
        {
            return heading;
        }
        return std::string(git::stateLetter(state)) + "  " + nameOf(file) + "   " + folderOf(file) + (oldFile.empty() ? "" : "  (was " + oldFile + ")") + (conflicts > 0 ? "  " + conflictsText(conflicts) : "");
    }

    void ChangeListItem::paint(BLContext& ctx, const newui::Rect& rect, std::size_t index, newui::ListController& controller)
    {
        newui::Item::paint(ctx, rect);
        const auto* list = dynamic_cast<const ChangesListController*>(&controller);
        const newui::Font uiFont = newui::FontManager::uiFont();
        const BLFont* font = uiFont.blFont();
        if (list == nullptr || index >= list->rows().size() || font == nullptr || !font->is_valid())
        {
            return;
        }
        using Role = newui::UIColorRole;
        const ChangeRow& row = list->rows()[index];
        const auto color = [this](Role role) { return newui::UIColorManager::colorFor(isSelected() ? Role::HighlightText : role).toBLRgba32(); };
        const newui::Rect& bounds = clientBounds();
        const BLFontMetrics& metrics = font->metrics();
        const double y = bounds.top() + (bounds.size().height - metrics.ascent - metrics.descent) * 0.5 + metrics.ascent;
        const bool bad = row.state == git::FileState::Conflicted || row.state == git::FileState::Deleted;
        ctx.save();
        ctx.clip_to_rect(BLRect(bounds.left(), bounds.top(), bounds.size().width, bounds.size().height));
        ctx.set_fill_style(color(bad ? Role::ErrorText : Role::LinkText));
        const std::string letter = git::stateLetter(row.state);
        newui::fillText(ctx, BLPoint(bounds.left() + (kLetterWidth - advanceOf(*font, letter)) * 0.5, y), *font, letter);
        const std::string name = nameOf(row.file);
        ctx.set_fill_style(color(Role::ControlText));
        newui::fillText(ctx, BLPoint(bounds.left() + kLetterWidth, y), *font, name);
        ctx.set_fill_style(color(Role::MutedText));
        newui::fillText(ctx, BLPoint(bounds.left() + kLetterWidth + advanceOf(*font, name) + 10.0, y), *font,
                        folderOf(row.file) + (row.oldFile.empty() ? "" : "  was " + row.oldFile) + (row.conflicts > 0 ? "  " + conflictsText(row.conflicts) : ""));
        ctx.restore();
    }

    void ChangesListController::setRows(std::vector<ChangeRow> rows)
    {
        rows_ = std::move(rows);
        std::vector<bool> headings;
        for (const ChangeRow& row : rows_)
        {
            headings.push_back(!row.heading.empty());
        }
        setHeadings(std::move(headings));
    }

    newui::ListItem* ChangesListController::createItem(std::size_t index)
    {
        if (isHeading(index))
        {
            return newui::GroupedListController::createItem(index);
        }
        if (pool_.empty())
        {
            return new ChangeListItem();
        }
        newui::ListItem* item = pool_.back().release();
        pool_.pop_back();
        return item;
    }

    void ChangesListController::releaseItem(newui::Item* item)
    {
        if (auto* row = dynamic_cast<ChangeListItem*>(item))
        {
            pool_.emplace_back(row);   // the base's pool holds another class
            return;
        }
        newui::GroupedListController::releaseItem(item);
    }

    template <typename T>
    T* ChangesPanel::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("ChangesPanel: gitpanel.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    ChangesPanel::ChangesPanel(GitModel& model) : model_(&model)
    {
        setName("changesPanelView");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("gitpanel"));
        if (content == nullptr)
        {
            throw std::runtime_error("ChangesPanel: gitpanel.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        hint_ = need<newui::Label>("gitMessageHint");
        count_ = need<newui::Label>("gitMessageCount");
        summary_ = need<newui::Label>("gitChangesSummary");
        message_ = need<newui::TextControl>("gitMessage");
        amend_ = need<newui::Toggle>("gitAmend");
        write_ = need<newui::Button>("gitWriteMessage");
        mergeText_ = need<newui::Label>("gitMergeText");
        giveUp_ = need<newui::Button>("gitGiveUpMerge");
        commitStaged_ = need<newui::Button>("gitCommitStaged");
        commitAll_ = need<newui::Button>("gitCommitAll");
        stage_ = need<newui::Button>("gitStage");
        discard_ = need<newui::Button>("gitDiscard");
        stageAll_ = need<newui::Button>("gitStageAll");
        unstageAll_ = need<newui::Button>("gitUnstageAll");
        list_ = need<newui::ListView>("gitChangesList");
        rows_ = new ChangesListController();
        list_->setController(rows_);                    // adopted, as the model
        list_->setModel(new newui::StringListModel());

        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(message_->model().onChanged, [this](newui::Model&) {
            countMessage();
            refreshButtons();
            return newui::SyncReturn::Ignored;
        });
        connect(amend_->onCheckedChanged, [this](newui::Toggle&) {
            refreshButtons();
            ask(Action::AmendChanged);
            return newui::SyncReturn::Handled;
        });
        for (const auto& [button, action] : { std::pair<newui::Button*, Action>{ write_, Action::WriteMessage },
                                              { giveUp_, Action::GiveUpMerge },
                                              { commitStaged_, Action::CommitStaged },
                                              { commitAll_, Action::CommitAll },
                                              { stage_, Action::Stage },
                                              { discard_, Action::Discard },
                                              { stageAll_, Action::StageAll },
                                              { unstageAll_, Action::UnstageAll } })
        {
            connect(button->onClick, [this, action = action](newui::Control&) {
                ask(action);
                return newui::SyncReturn::Handled;
            });
        }
        connect(list_->onSelectionChanged, [this](newui::ListView&) {
            const std::optional<std::size_t> at = list_->selectedIndex();
            if (at && rows_->isHeading(*at))
            {
                list_->setSelectedIndex(rows_->nextSelectable(*at, selectedRow_));
            }
            else if (at)
            {
                selectedRow_ = *at;
            }
            refreshButtons();
            return newui::SyncReturn::Handled;
        });
        connect(list_->onMouseUp, [this](newui::View&, const newui::Point&, std::uint32_t buttons, std::uint32_t) {
            if (selected())
            {
                ask((buttons & newui::mbmRightButton) != 0 ? Action::Menu : Action::Diff);   // the press selected the row
            }
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onKeyDown, [this](newui::View&, std::uint32_t, int, int, std::uint32_t key) {
            if (key != newui::vkReturn || !selected())
            {
                return newui::SyncReturn::Ignored;
            }
            ask(Action::Diff);
            return newui::SyncReturn::Handled;
        });
        countMessage();
        refresh();
    }

    void ChangesPanel::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void ChangesPanel::ask(Action action)
    {
        newui::RunLoop::current().post(this, [this, action]() { onAction(*this, action); });
    }

    std::string ChangesPanel::message() const
    {
        const std::string text = newui::utf16ToUtf8(message_->text());
        const std::size_t first = text.find_first_not_of(" \t\r\n");
        return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    }

    void ChangesPanel::setMessage(const std::string& message)
    {
        message_->setText(newui::utf8ToUtf16(message));
        countMessage();
        refreshButtons();
    }

    bool ChangesPanel::amend() const
    {
        return amend_->isChecked();
    }

    void ChangesPanel::setAmend(bool amend)
    {
        amend_->setChecked(amend);
    }

    void ChangesPanel::setWriting(bool writing)
    {
        writing_ = writing;
        refreshButtons();
    }

    void ChangesPanel::takeFocus()
    {
        if (newui::RootView* root = rootView())
        {
            root->takeKeyboard(message_);
        }
    }

    std::optional<ChangeRow> ChangesPanel::selected() const
    {
        const std::optional<std::size_t> at = list_->selectedIndex();
        return at && *at < rows_->rows().size() && !rows_->isHeading(*at) ? std::optional<ChangeRow>(rows_->rows()[*at]) : std::nullopt;
    }

    void ChangesPanel::countMessage()
    {
        const std::u16string text = message_->text();
        const std::size_t end = text.find_first_of(u"\r\n");
        std::size_t length = 0;
        for (std::size_t i = 0; i < text.size() && i < end; ++i)
        {
            length += text[i] >= 0xDC00 && text[i] < 0xE000 ? 0 : 1;   // a pair is one character
        }
        count_->setText(std::to_string(length) + " / " + std::to_string(kFirstLine));
        hint_->setText(length > kFirstLine ? "The first line is long: many tools cut it off" : "Message for the commit");
    }

    void ChangesPanel::refreshButtons()
    {
        const bool ready = model_ != nullptr && model_->ready() && model_->action().empty();
        const std::size_t staged = ready ? model_->stagedCount() : 0;
        const std::size_t changed = ready ? model_->changedCount() : 0;
        const bool text = !message().empty() || amend();
        const std::optional<ChangeRow> row = selected();
        const bool open = ready && model_->conflictedCount() > 0;   // git commits nothing until they are settled
        const bool merging = ready && model_->merge().kind == git::MergeState::Kind::Merge;
        commitStaged_->setText(merging ? "Commit Merge" : "Commit Staged");
        commitStaged_->setEnabled(ready && !open && text && (staged > 0 || amend() || merging));
        commitAll_->setEnabled(ready && !open && text && changed > 0);
        giveUp_->setEnabled(merging);
        write_->setEnabled(staged > 0 && !writing_);
        write_->setText(writing_ ? "Writing..." : "Write with Claude");
        stage_->setEnabled(ready && row);
        stage_->setText(row && row->staged ? "Unstage" : "Stage");
        discard_->setEnabled(ready && row && !row->staged && row->state != git::FileState::Conflicted);
        stageAll_->setEnabled(changed > 0);
        unstageAll_->setEnabled(staged > 0);
    }

    void ChangesPanel::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        refreshMerge();
        std::vector<ChangeRow> rows;
        for (const git::StatusEntry& entry : model_->status().entries)
        {
            if (entry.conflicted)
            {
                rows.push_back({ std::string(), entry.path, std::string(), false, git::FileState::Conflicted, model_->conflictsIn(entry.path) });
            }
        }
        if (!rows.empty())
        {
            rows.insert(rows.begin(), { "Conflicts (" + std::to_string(rows.size()) + ")", {}, {}, false, git::FileState::Conflicted });
        }
        for (const bool staged : { true, false })
        {
            std::vector<ChangeRow> part;
            for (const git::StatusEntry& entry : model_->status().entries)
            {
                if (entry.ignored || entry.conflicted || !(staged ? entry.isStaged() : entry.isUnstaged()))
                {
                    continue;
                }
                part.push_back({ std::string(), entry.path, staged ? entry.oldPath : std::string(), staged, staged ? entry.stagedState() : entry.unstagedState() });
            }
            if (!part.empty())
            {
                rows.push_back({ (staged ? "Staged (" : "Changes (") + std::to_string(part.size()) + ")", {}, {}, staged });
                rows.insert(rows.end(), part.begin(), part.end());
            }
        }
        const git::Status& status = model_->status();
        summary_->setText(model_->state() == GitModel::State::None      ? model_->note()
                          : model_->state() == GitModel::State::Reading ? "Reading..."
                          : rows.empty()                                ? "Nothing to commit on " + model_->branchText()
                                                                        : "On " + model_->branchText() + (status.commit.empty() ? " (no commit yet)" : ""));
        if (rows != rows_->rows())
        {
            const std::optional<ChangeRow> before = selected();
            list_->clearSelection();
            auto* texts = static_cast<newui::StringListModel*>(list_->model());
            texts->items().clear();
            rows_->setRows(rows);
            for (const ChangeRow& row : rows)
            {
                texts->items().push_back(row.text());
            }
            texts->onChanged(*texts);
            std::optional<std::size_t> again;
            for (std::size_t i = 0; before && i < rows.size(); ++i)
            {
                // The same file, in the same list if it is still there.
                if (rows[i].heading.empty() && rows[i].file == before->file && (!again || rows[i].staged == before->staged))
                {
                    again = i;
                }
            }
            if (again)
            {
                list_->setSelectedIndex(again);
            }
        }
        refreshButtons();
    }

    void ChangesPanel::refreshMerge()
    {
        using Kind = git::MergeState::Kind;
        const git::MergeState& merge = model_->merge();
        const std::size_t open = model_->conflictedCount();
        const std::string left = open == 0 ? "every conflict is settled" : std::to_string(open) + (open == 1 ? " file to settle" : " files to settle");
        std::string text;
        switch (merge.kind)
        {
        case Kind::None:
            text = open > 0 ? left : std::string();   // of a stash, say
            break;
        case Kind::Merge:
            text = "Merging " + merge.theirs + " into " + merge.mine + ": " + left;
            break;
        case Kind::Rebase:
            text = "Rebasing " + merge.theirs + " onto " + merge.mine + ": " + left + (open == 0 ? "; go on in a terminal with git rebase --continue" : "");
            break;
        case Kind::CherryPick:
            text = "Picking " + merge.theirs + " into " + merge.mine + ": " + left;
            break;
        case Kind::Revert:
            text = "Taking back a commit on " + merge.mine + ": " + left;
            break;
        }
        auto* row = need<newui::SubView>("gitMergeRow");
        mergeText_->setText(text);
        const bool button = merge.kind == Kind::Merge;
        if (row->isVisible() == text.empty() || giveUp_->isVisible() != button)
        {
            giveUp_->setVisible(button);
            row->setDesiredSize(newui::Size(0.0f, button ? kMergeRow : kMergeText));
            row->setVisible(!text.empty());
            row->parent()->updateLayout();
        }
        if (merge.message != mergeMessage_)
        {
            const std::string before = std::exchange(mergeMessage_, merge.message);
            if (message().empty() || message() == before)
            {
                setMessage(merge.message);
            }
        }
    }

    void ChangesPanel::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const std::optional<std::size_t> selected = list_->selectedIndex();
        const newui::Point origin = rootToLocal(list_->localToRoot(newui::Point(0.0f, 0.0f)));
        float top = origin.y;
        for (std::size_t i = 0; i < rows_->rows().size(); ++i)
        {
            const ChangeRow& row = rows_->rows()[i];
            newui::AutomationItem item;
            item.kind = !row.heading.empty() ? "heading" : row.state == git::FileState::Conflicted ? "conflict" : row.staged ? "staged" : "unstaged";
            item.text = row.heading.empty() ? row.file : row.heading;
            item.detail = row.heading.empty() ? git::stateName(row.state) + std::string(row.conflicts > 0 ? ", " + conflictsText(row.conflicts) : "") : std::string();
            item.selected = selected == i;
            const float height = rows_->itemHeight(i);
            item.bounds = newui::Rect(origin.x, top, list_->bounds().size().width, height);
            top += height;
            out.push_back(std::move(item));
        }
    }
}
