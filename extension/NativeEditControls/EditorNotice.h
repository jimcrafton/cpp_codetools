#pragma once

#include <newui/subview.h>

#include <string>

namespace newui
{
    class Button;
    class Label;
}

namespace CodeToolsVsix
{
    // A line above an editor's text about the whole file, with one button (editornotice.newui). Hidden until show().
    // Base: newui::SubView. Owner: the editor's host view (addChild).
    class EditorNotice : public newui::SubView
    {
    public:
        static constexpr float kHeight = 28.0f;   // editornotice.newui

        EditorNotice();

        void show(const std::string& message, const std::string& action);
        void hide();
        // Empty while hidden.
        std::string message() const;

        newui::Delegate<EditorNotice> onAction;   // the button

    private:
        void load();

        // In the loaded child; null until the first show().
        newui::Label* text_ = nullptr;
        newui::Button* action_ = nullptr;
    };
}
