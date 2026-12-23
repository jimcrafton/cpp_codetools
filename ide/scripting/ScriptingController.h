#pragma once

#include "../IdeContext.h"

#include <newui/controllers.h>

namespace codetools
{
    class PythonConsolePanel;
    class ScriptConsoleModel;

    // Python scripting in the IDE (docs/feature-roadmap.md, feature 37): the Python Console panel and the interpreter behind
    // it. Only the user runs Python; MCP cannot.
    class ScriptingController : public newui::Controller
    {
    public:
        // Adds the panel and view.pythonConsole. Before the docks are built.
        void bind(IdeContext& context);
        // Stops the script and Python (the window is closing).
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void show();

        IdeContext* context_ = nullptr;
        ScriptConsoleModel* model_ = nullptr;     // owned (createOwned)
        PythonConsolePanel* panel_ = nullptr;     // owned by the dock panel's view tree; null once that is gone
    };
}
