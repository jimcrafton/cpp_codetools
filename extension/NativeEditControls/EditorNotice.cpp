#include "EditorNotice.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/layout.h>

#include <stdexcept>

namespace CodeToolsVsix
{
    EditorNotice::EditorNotice()
    {
        setName("editorNotice");
        setVisible(false);
        setDesiredSize(newui::Size(0.0f, kHeight));
        setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    }

    void EditorNotice::load()
    {
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("editornotice"));
        if (content == nullptr)
        {
            throw std::runtime_error("EditorNotice::load: editornotice.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        text_ = findView<newui::Label>("editorNoticeText");
        action_ = findView<newui::Button>("editorNoticeAction");
        if (text_ == nullptr || action_ == nullptr)
        {
            throw std::runtime_error("EditorNotice::load: editornotice.newui lacks a view");
        }
        connect(action_->onClick, [this](newui::Control&) {
            onAction.syncCall(*this);
            return newui::SyncReturn::Handled;
        });
    }

    void EditorNotice::show(const std::string& message, const std::string& action)
    {
        if (text_ == nullptr)
        {
            load();
        }
        text_->setText(message);
        action_->setText(action);
        if (!isVisible())
        {
            setVisible(true);
            if (parent() != nullptr)
            {
                parent()->updateLayout();
            }
        }
    }

    void EditorNotice::hide()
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

    std::string EditorNotice::message() const
    {
        return isVisible() && text_ != nullptr ? text_->text() : std::string();
    }
}
