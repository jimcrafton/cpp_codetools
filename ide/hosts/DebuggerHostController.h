#pragma once

#include "../IdeContext.h"

#include <dbg/service.h>
#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <string>

namespace codetools
{
    class DebuggerController;
    class RunController;

    // The debugger for Python: the debug_* commands MCP has, over the session the Debug panel shows, at the full policy (a script
    // has the user's rights). MCP keeps its own DebugService, with its policy and launch folders.
    class DebuggerHostController : public newui::Controller, public scripting::DebuggerHost
    {
    public:
        DebuggerHostController(DebuggerController& debugger, RunController& run);

        void startDebugging(const scripting::DebugStart& start) override;
        std::string debugStartError() override;
        std::string debugCommand(const std::string& name, const std::string& arguments) override;

    private:
        DebuggerController& debugger_;
        RunController& run_;
        dbg::DebugService service_;
        bool byF5_ = false;   // the last start was the RunController's, which knows why it failed
    };
}
