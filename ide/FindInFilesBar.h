#pragma once

#include "FileSearch.h"

#include <newui/delegate.h>
#include <newui/subview.h>

#include <cstdint>
#include <string>

namespace newui
{
    class Button;
    class Label;
    class TextField;
    class ToolbarButton;
}

namespace codetools
{
    // Find in Files' box (findinfiles.newui), above the References panel's list: the text and how it is matched, the files,
    // and what replaces it. Base: newui::SubView. Owner: the References dock panel's body (addChild).
    class FindInFilesBar : public newui::SubView
    {
    public:
        FindInFilesBar();

        TextMatcher::Options what() const;
        std::string globs() const;
        std::string replacement() const;
        void setText(const std::string& text);
        // A hint, or what is wrong with the text.
        void setHint(const std::string& hint, bool error);
        void setRunning(bool running);
        // The keyboard to the text, all of it selected.
        void takeFocus();

        newui::Delegate<FindInFilesBar> onFind;
        // Replace All; true: list the changes first.
        newui::Delegate<FindInFilesBar, bool> onReplace;
        // Escape, or the close button.
        newui::Delegate<FindInFilesBar> onEscape;
        newui::Delegate<FindInFilesBar> onCloseRequested;

    protected:
        void beforeDestruction() override;

    private:
        template <typename T>
        T* need(const char* name);
        // Out of the view's own event: what listens may show another view, or take the keyboard elsewhere.
        template <typename... Args>
        void fire(newui::Delegate<FindInFilesBar, Args...>& event, Args... args);
        void watchKeys(newui::TextField& field, bool replaces);

        // In the loaded child.
        newui::TextField* text_ = nullptr;
        newui::TextField* globs_ = nullptr;
        newui::TextField* with_ = nullptr;
        newui::ToolbarButton* case_ = nullptr;
        newui::ToolbarButton* word_ = nullptr;
        newui::ToolbarButton* regex_ = nullptr;
        newui::Button* find_ = nullptr;
        newui::Label* hint_ = nullptr;
    };
}
