#pragma once

#include <newui/delegate.h>
#include <newui/subview.h>

#include <string>

namespace newui
{
    class Button;
    class Label;
}

namespace codetools
{
    // The bar above the text of a file in conflict (conflictbar.newui). It says what the user asks for; ConflictController does
    // it. Base: newui::SubView. Owner: the editor's host view (CppEditor::addBar()).
    class ConflictBar : public newui::SubView
    {
    public:
        static constexpr float kHeight = 32.0f;

        enum class Action
        {
            Previous,
            Next,
            Undo,
            Merge,    // the merge editor
            More,     // the menu
            Primary   // what `primary` says
        };
        struct State
        {
            std::string text;
            std::string primary;    // empty: no button
            bool several = false;   // there is a next one
            bool canUndo = false;
            bool open = false;      // conflicts are left: the buttons for them show
            bool operator==(const State& other) const
            {
                return text == other.text && primary == other.primary && several == other.several && canUndo == other.canUndo && open == other.open;
            }
        };

        ConflictBar();
        void show(const State& state);
        void hide();

        newui::Delegate<ConflictBar, Action> onAction;

    private:
        template <typename T>
        T* need(const char* name);

        State state_;
        // In the loaded child.
        newui::Label* text_ = nullptr;
        newui::Button* previous_ = nullptr;
        newui::Button* next_ = nullptr;
        newui::Button* undo_ = nullptr;
        newui::Button* merge_ = nullptr;
        newui::Button* more_ = nullptr;
        newui::Button* primary_ = nullptr;
    };
}
