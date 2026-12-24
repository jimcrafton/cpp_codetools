#pragma once

#include <newui/subview.h>

namespace newui
{
    class Button;
    class TextControl;
    class TextField;
}

namespace codetools
{
    class ScriptConsoleModel;
    class ScriptHandlersView;

    // What the Python Console panel shows (pythonconsole.newui): the transcript above one input line. Enter runs the line, Up
    // and Down walk the lines run before, Escape or Cancel stops the script, Handlers shows and hides the event handlers.
    // Base: newui::SubView. Owner: the dock panel's body (addChild).
    class PythonConsolePanel : public newui::SubView
    {
    public:
        explicit PythonConsolePanel(ScriptConsoleModel& model);

        // The keyboard to the input line.
        void takeFocus();

    private:
        template <typename T>
        T* need(const char* name);
        void refresh();
        void recall(int direction);

        ScriptConsoleModel* model_;   // null once it is gone
        // In the loaded child.
        newui::TextControl* output_ = nullptr;
        newui::TextField* input_ = nullptr;
        newui::Button* cancel_ = nullptr;
        newui::Button* handlersButton_ = nullptr;
        ScriptHandlersView* handlers_ = nullptr;   // a child
    };
}
