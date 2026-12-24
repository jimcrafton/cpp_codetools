#pragma once

#include "IdeContext.h"

#include <DebugController.h>
#include <DebugDialogs.h>

#include <claudepanel/context_chips.h>
#include <newui/controllers.h>
#include <newui/delegate.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace CodeToolsVsix
{
    class DebugPanels;
}

namespace newui
{
    class Button;
}

namespace codetools
{
    // The debugger: the "debug" panel (call stack, locals, watch, breakpoints, console), the gutter's breakpoint and current-line
    // marks in every open C++ tab, and the debug.* commands.
    class DebuggerController : public newui::Controller
    {
    public:
        static constexpr int kPollMs = 50;

        DebuggerController();
        ~DebuggerController() override;

        void bind(IdeContext& context);
        // Starts polling the session (needs the run loop).
        void start();

        // What "Start Debugging..." launched last; remembered per folder by WorkspaceController.
        CodeToolsVsix::DebugLaunchChoice& launchChoice() { return launch_; }
        // RunController's F5 and Shift+F5 end up here.
        bool active() const { return debug_.active(); }
        dbg::Result startLaunch();   // launchChoice()
        dbg::Result launch(const dbg::LaunchOptions& options);   // a failure is in the Output panel too
        // Launched, and not yet past the loader's first stop.
        bool launching() const { return debug_.passingInitialBreak(); }
        void resume() { debug_.resume(); }
        void stop() { debug_.stop(); }
        // Ends the session and lets go of the panel's views, while they still exist (the window is closing).
        void shutdown();
        // A short state for the status bar ("" when idle).
        std::string stateText() const;
        // The session the panels show (thread-safe; MCP's debug_* tools drive it).
        dbg::DebugSession& session() { return debug_.session(); }

        // The stop, for Claude: why, where, the top frames and (withLocals) the selected frame's locals. Paths under
        // `folder` are made relative to it. Nothing when the program is not stopped.
        std::optional<claudepanel::ContextChips::Stop> claudeStop(bool withLocals, const std::string& folder) const;
        // The Debug panel's "Ask Claude why".
        std::function<void()> onAskClaudeWhy;
        // The program stopped (a breakpoint, a step, an exception), not its exit.
        newui::Delegate<DebuggerController, const scripting::DebugStop&> onStopped;
        static std::string stopReason(const dbg::StopInfo& stop);

    protected:
        void beforeDestruction() override;

    private:
        void refreshMarks();
        void showLocation(const dbg::SourceLocation& where);
        std::uint32_t caretLine() const;

        IdeContext* context_ = nullptr;
        CodeToolsVsix::DebugController debug_;
        std::unique_ptr<CodeToolsVsix::DebugPanels> panels_;
        CodeToolsVsix::DebugLaunchChoice launch_;
        std::string attachSymbols_;
        dbg::SourceLocation current_;
        std::size_t markedTabs_ = static_cast<std::size_t>(-1);
        bool wasIdle_ = true;
        newui::Button* askClaude_ = nullptr;
    };
}
