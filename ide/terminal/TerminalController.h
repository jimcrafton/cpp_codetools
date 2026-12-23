#pragma once

#include "../IdeContext.h"
#include "PtySession.h"

#include <newui/controllers.h>

namespace codetools
{
    class ExplorerController;

    // The terminal, as far as TM-0 goes (docs/feature-roadmap.md, feature 38): one shell in the open folder, its raw output in
    // the Output panel's Program tab. Nothing can be typed yet. Only the user's command starts it; MCP cannot.
    class TerminalController : public newui::Controller
    {
    public:
        // Adds terminal.toggle. After the other controllers' bind().
        void bind(IdeContext& context, ExplorerController& explorer);
        // Ends the shell and everything it started (the window is closing).
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void toggle();

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        PtySession session_;   // last: destroyed first
    };
}
