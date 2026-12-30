#include "ConflictBar.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/layout.h>

#include <memory>
#include <stdexcept>
#include <utility>

namespace codetools
{
    template <typename T>
    T* ConflictBar::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("ConflictBar: conflictbar.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    ConflictBar::ConflictBar()
    {
        setName("conflictBar");
        setVisible(false);
        setDesiredSize(newui::Size(0.0f, kHeight));
        setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("conflictbar"));
        if (content == nullptr)
        {
            throw std::runtime_error("ConflictBar: conflictbar.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        text_ = need<newui::Label>("conflictText");
        previous_ = need<newui::Button>("conflictPrevious");
        next_ = need<newui::Button>("conflictNext");
        undo_ = need<newui::Button>("conflictUndo");
        merge_ = need<newui::Button>("conflictMerge");
        more_ = need<newui::Button>("conflictMore");
        primary_ = need<newui::Button>("conflictPrimary");
        for (const auto& [button, action] : { std::pair<newui::Button*, Action>{ previous_, Action::Previous },
                                              { next_, Action::Next },
                                              { undo_, Action::Undo },
                                              { merge_, Action::Merge },
                                              { more_, Action::More },
                                              { primary_, Action::Primary } })
        {
            connect(button->onClick, [this, action = action](newui::Control&) {
                onAction(*this, action);
                return newui::SyncReturn::Handled;
            });
        }
    }

    void ConflictBar::show(const State& state)
    {
        if (isVisible() && state == state_)
        {
            return;
        }
        state_ = state;
        text_->setText(state.text);
        previous_->setVisible(state.open);
        next_->setVisible(state.open);
        merge_->setVisible(state.open);
        more_->setVisible(state.open);
        previous_->setEnabled(state.several);
        next_->setEnabled(state.several);
        undo_->setEnabled(state.canUndo);
        primary_->setVisible(!state.primary.empty());
        primary_->setText(state.primary);
        text_->parent()->updateLayout();
        if (!isVisible())
        {
            setVisible(true);
            if (parent() != nullptr)
            {
                parent()->updateLayout();
            }
        }
    }

    void ConflictBar::hide()
    {
        if (isVisible())
        {
            setVisible(false);
            if (parent() != nullptr)
            {
                parent()->updateLayout();
            }
        }
    }
}
