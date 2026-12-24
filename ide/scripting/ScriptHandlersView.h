#pragma once

#include <newui/subview.h>

namespace newui
{
    class Button;
    class Label;
}

namespace codetools
{
    class ScriptConsoleModel;

    // The Python Console's list of event handlers (scripthandlers.newui): event, function and who added it, each with Remove,
    // and Remove All. Hidden until the console's Handlers button shows it.
    // Base: newui::SubView. Owner: PythonConsolePanel (addChild).
    class ScriptHandlersView : public newui::SubView
    {
    public:
        static constexpr float kRowHeight = 26.0f;      // scripthandlerrow.newui
        static constexpr float kHeaderHeight = 30.0f;   // scripthandlers.newui
        static constexpr float kMaxRowsHeight = 3 * kRowHeight;   // the rest scrolls; the transcript stays in view

        explicit ScriptHandlersView(ScriptConsoleModel& model);

    private:
        void refresh();

        ScriptConsoleModel* model_;   // null once it is gone
        std::vector<unsigned long long> shown_;   // the rows' handlers
        // In the loaded child.
        newui::Label* title_ = nullptr;
        newui::Button* removeAll_ = nullptr;
        newui::SubView* rows_ = nullptr;
    };
}
