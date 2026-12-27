#include "FindInFilesBar.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    template <typename T>
    T* FindInFilesBar::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("FindInFilesBar: findinfiles.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    template <typename... Args>
    void FindInFilesBar::fire(newui::Delegate<FindInFilesBar, Args...>& event, Args... args)
    {
        newui::RunLoop::current().post(this, [this, &event, args...]() { event(*this, args...); });
    }

    FindInFilesBar::FindInFilesBar()
    {
        setName("findInFilesBar");
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("findinfiles"));
        if (content == nullptr)
        {
            throw std::runtime_error("FindInFilesBar: findinfiles.newui cannot be loaded");
        }
        setDesiredSize(content->desiredSize());
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        text_ = need<newui::TextField>("findInFilesText");
        globs_ = need<newui::TextField>("findInFilesGlobs");
        with_ = need<newui::TextField>("findInFilesWith");
        case_ = need<newui::ToolbarButton>("findInFilesCase");
        word_ = need<newui::ToolbarButton>("findInFilesWord");
        regex_ = need<newui::ToolbarButton>("findInFilesRegex");
        find_ = need<newui::Button>("findInFilesFind");
        hint_ = need<newui::Label>("findInFilesHint");
        watchKeys(*text_, false);
        watchKeys(*globs_, false);
        watchKeys(*with_, true);
        connect(find_->onClick, [this](newui::Control&) {
            fire(onFind);
            return newui::SyncReturn::Handled;
        });
        connect(need<newui::Button>("findInFilesReplace")->onClick, [this](newui::Control&) {
            fire(onReplace, false);
            return newui::SyncReturn::Handled;
        });
        connect(need<newui::Button>("findInFilesPreview")->onClick, [this](newui::Control&) {
            fire(onReplace, true);
            return newui::SyncReturn::Handled;
        });
        connect(need<newui::ToolbarButton>("findInFilesClose")->onClick, [this](newui::Control&) {
            fire(onCloseRequested);
            return newui::SyncReturn::Handled;
        });
    }

    void FindInFilesBar::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::SubView::beforeDestruction();
    }

    void FindInFilesBar::watchKeys(newui::TextField& field, bool replaces)
    {
        connect(field.onKeyPreview, [this, replaces](newui::TextField&, std::uint32_t mask, int, int, std::uint32_t key) {
            if (key == newui::vkEscape)
            {
                fire(onEscape);
                return newui::SyncReturn::Handled;
            }
            if (key == newui::vkReturn && replaces)
            {
                fire(onReplace, (mask & newui::kmShift) != 0);
                return newui::SyncReturn::Handled;
            }
            if (key == newui::vkReturn)
            {
                fire(onFind);
                return newui::SyncReturn::Handled;
            }
            return newui::SyncReturn::Ignored;
        });
    }

    TextMatcher::Options FindInFilesBar::what() const
    {
        TextMatcher::Options options;
        options.text = newui::utf16ToUtf8(text_->text());
        options.matchCase = case_->isChecked();
        options.wholeWord = word_->isChecked();
        options.regex = regex_->isChecked();
        return options;
    }

    std::string FindInFilesBar::globs() const
    {
        return newui::utf16ToUtf8(globs_->text());
    }

    std::string FindInFilesBar::replacement() const
    {
        return newui::utf16ToUtf8(with_->text());
    }

    void FindInFilesBar::setText(const std::string& text)
    {
        text_->setText(newui::utf8ToUtf16(text));
    }

    void FindInFilesBar::setHint(const std::string& hint, bool error)
    {
        hint_->setTextRole(error ? "ErrorText" : "MutedText");
        hint_->setText(hint);
    }

    void FindInFilesBar::setRunning(bool running)
    {
        find_->setText(running ? "Stop" : "Find");
    }

    void FindInFilesBar::takeFocus()
    {
        if (newui::RootView* root = rootView())
        {
            root->setFocusedSubView(text_);
            text_->selectAll();
        }
    }
}
