#include "InlineEditField.h"

#include <newui/controls.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

namespace CodeToolsVsix
{
    InlineEditField::InlineEditField()
    {
        setName("inlineEditField");
        setVisible(false);
        field_ = new newui::TextField();
        field_->setName("inlineEditText");
        addChild(field_);
        list_ = new newui::ListView();
        list_->setName("inlineEditCompletions");
        list_->setModel(new newui::StringListModel());   // adopted
        list_->setRowHeight(kRowHeight);
        list_->setVisible(false);
        addChild(list_);
        error_ = new newui::Label();
        error_->setName("inlineEditError");
        error_->setTextRole("ErrorText");
        error_->style().setBackgroundRole("ControlBackground");
        error_->setVisible(false);
        addChild(error_);

        field_->onReturnPressed.add([this](newui::TextField&) {
            if (list_->isVisible() && list_->selectedIndex().has_value()) {
                takeCompletion();
            }
            commit();
            return newui::SyncReturn::Handled;
        });
        // Before the field's own keys: Up/Down would move its caret.
        field_->onKeyPreview.add([this](newui::TextField&, std::uint32_t, int, int, std::uint32_t vk) {
            if (!editing_) {
                return newui::SyncReturn::Ignored;
            }
            if (vk == newui::vkEscape) {
                if (list_->isVisible()) {
                    offered_.clear();
                    place();
                } else {
                    cancel();
                    onCancelled(*this);
                }
                return newui::SyncReturn::Handled;
            }
            if (list_->isVisible() && (vk == newui::vkUpArrow || vk == newui::vkDownArrow)) {
                moveCompletion(vk == newui::vkUpArrow ? -1 : 1);
                return newui::SyncReturn::Handled;
            }
            if (list_->isVisible() && vk == newui::vkTab) {
                takeCompletion();
                return newui::SyncReturn::Handled;
            }
            return newui::SyncReturn::Ignored;
        });
        field_->model().onChanged.add([this](newui::Model&) {
            if (editing_ && !filling_ && error_->isVisible()) {
                showError(std::string());
            }
            if (editing_ && completes_ && !filling_) {
                refreshCompletions();
            }
            return newui::SyncReturn::Handled;
        });
        // Focus going elsewhere commits, after the click that moved it: a click on the list picks first.
        field_->onLostFocus.add([this](newui::View&) {
            newui::RunLoop::current().post(this, [this]() {
                newui::RootView* root = rootView();
                newui::View* focused = root != nullptr ? root->focusedSubView() : nullptr;
                if (editing_ && focused != field_ && focused != list_) {
                    leave();
                }
            });
            return newui::SyncReturn::Ignored;
        });
        list_->onSelectionChanged.add([this](newui::ListView&) {
            newui::RootView* root = rootView();
            if (editing_ && root != nullptr && root->focusedSubView() == list_) {
                takeCompletion();   // a click
            }
            return newui::SyncReturn::Handled;
        });
    }

    void InlineEditField::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void InlineEditField::begin(const newui::Rect& rect, const std::string& text, bool completes, bool commitsUnchanged, Leaving leaving)
    {
        commitsUnchanged_ = commitsUnchanged;
        leaving_ = leaving;
        error_->setText(std::string());
        error_->setVisible(false);
        setOver(rect);
        original_ = text;
        completes_ = completes;
        offered_.clear();
        filling_ = true;
        field_->setText(newui::utf8ToUtf16(text));
        filling_ = false;
        editing_ = true;
        if (completes_) {
            refreshCompletions();
        }
        place();
        setVisible(true);
        field_->setVisible(true);
        field_->selectAll();
        if (newui::RootView* root = rootView()) {
            root->setFocusedSubView(field_);
        }
        redraw();
    }

    void InlineEditField::setOver(const newui::Rect& rect)
    {
        over_ = rect;
        if (over_.size().width < kMinWidth) {
            over_ = newui::Rect(over_.left(), over_.top(), kMinWidth, over_.size().height);
        }
    }

    void InlineEditField::moveTo(const newui::Rect& rect)
    {
        setOver(rect);
        place();
    }

    void InlineEditField::showError(const std::string& message)
    {
        error_->setText(message);
        error_->setVisible(!message.empty());
        place();
    }

    std::string InlineEditField::error() const
    {
        return error_->isVisible() ? error_->text() : std::string();
    }

    void InlineEditField::place()
    {
        const float rows = static_cast<float>(offered_.size());
        const float errorHeight = error_->isVisible() ? kRowHeight : 0.0f;
        const float height = over_.size().height + errorHeight + (offered_.empty() ? 0.0f : rows * kRowHeight + 4.0f);
        const float errorWidth = static_cast<float>(error_->text().size()) * kErrorCharWidth + 8.0f;
        const float width = error_->isVisible() && errorWidth > over_.size().width ? errorWidth : over_.size().width;
        setBounds(newui::Rect(over_.left(), over_.top(), width, height));
        field_->setBounds(newui::Rect(0.0f, 0.0f, over_.size().width, over_.size().height));
        error_->setBounds(newui::Rect(0.0f, over_.size().height, width, errorHeight));
        list_->setBounds(newui::Rect(0.0f, over_.size().height + errorHeight, over_.size().width, height - over_.size().height - errorHeight));
        list_->setVisible(!offered_.empty());
        if (newui::View* parentView = parent()) {
            parentView->redraw();
        }
    }

    void InlineEditField::refreshCompletions()
    {
        offered_.clear();
        onCompletionsWanted.syncCallFirst(*this, newui::utf16ToUtf8(field_->text()), offered_);
        if (offered_.size() > kMaxCompletions) {
            offered_.resize(kMaxCompletions);
        }
        auto* model = dynamic_cast<newui::StringListModel*>(list_->model());
        list_->clearSelection();
        model->clear();
        for (const std::string& item : offered_) {
            model->addItem(item);
        }
        place();
    }

    void InlineEditField::moveCompletion(int step)
    {
        if (offered_.empty()) {
            return;
        }
        const std::optional<std::size_t> now = list_->selectedIndex();
        std::size_t next = 0;
        if (now.has_value()) {
            next = step < 0 ? (*now == 0 ? offered_.size() - 1 : *now - 1) : (*now + 1) % offered_.size();
        } else if (step < 0) {
            next = offered_.size() - 1;
        }
        list_->setSelectedIndex(next);
    }

    void InlineEditField::takeCompletion()
    {
        const std::optional<std::size_t> at = list_->selectedIndex();
        const std::size_t index = at.has_value() ? *at : 0;
        if (index >= offered_.size()) {
            return;
        }
        filling_ = true;
        field_->setText(newui::utf8ToUtf16(offered_[index]));
        filling_ = false;
        offered_.clear();
        place();
        if (newui::RootView* root = rootView()) {
            root->setFocusedSubView(field_);
        }
    }

    void InlineEditField::commit()
    {
        if (!editing_) {
            return;
        }
        const std::string text = newui::utf16ToUtf8(field_->text());
        end();   // before the edit, which can move focus again
        if (!text.empty() && (text != original_ || commitsUnchanged_)) {
            onCommitted(*this, text);
        } else if (leaving_ == Leaving::Cancels) {
            onCancelled(*this);
        }
    }

    void InlineEditField::leave()
    {
        if (leaving_ == Leaving::Commits) {
            commit();
            return;
        }
        cancel();
        onCancelled(*this);
    }

    void InlineEditField::cancel()
    {
        if (editing_) {
            end();
        }
    }

    void InlineEditField::end()
    {
        editing_ = false;
        offered_.clear();
        setVisible(false);
        field_->setVisible(false);
        list_->setVisible(false);
        error_->setVisible(false);
        newui::RootView* root = rootView();
        if (root != nullptr && (root->focusedSubView() == field_ || root->focusedSubView() == list_)) {
            root->setFocusedSubView(parent() != nullptr ? dynamic_cast<newui::SubView*>(parent()) : nullptr);
        }
        if (newui::View* parentView = parent()) {
            parentView->redraw();
        }
    }
}
