#pragma once

#include <newui/delegate.h>
#include <newui/geometry.h>
#include <newui/subview.h>

#include <string>

namespace newui
{
    class Frame;
    class PopupTool;
}

namespace codetools
{
    // What a change bar opens (changepeek.newui): the lines as they were committed, Revert, Stage, and the change before and
    // after. It says what was asked once it has closed itself. Base: newui::SubView. Owner: its popup (addChild).
    class ChangePeek : public newui::SubView
    {
    public:
        enum class Action
        {
            Revert,
            Stage,
            Diff,
            Next,
            Previous
        };
        struct Content
        {
            std::string title;      // "Line 12 changed (1 of 3)"
            std::wstring oldText;   // empty: lines were only added
            bool several = false;   // there is a next one
        };

        // At a change bar (screen coordinates), inside the window. Null when it can't be shown.
        static ChangePeek* show(newui::Frame& frame, const newui::Rect& anchor, const Content& content);

        newui::Delegate<ChangePeek, Action> onAction;
        void close();

    private:
        static constexpr float kWidth = 620.0f;
        static constexpr float kChrome = 96.0f;   // all but the text
        static constexpr float kLineHeight = 17.0f;
        static constexpr std::size_t kMostLines = 14;

        ChangePeek(newui::PopupTool& popup, const Content& content);
        void act(Action action);

        newui::PopupTool* popup_;   // this view's window: it goes first or with it
    };
}
