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
        // A failure is in the Output panel too. `target`: what was built for it, empty for a program that was picked.
        dbg::Result launch(const dbg::LaunchOptions& options, const std::string& target = {});
        // A program on a host (options.host), with a debugger that runs there. Only for the user's F5.
        dbg::Result launchOn(std::unique_ptr<dbg::IDebugSession> debugger, const dbg::LaunchOptions& options, const std::string& target);
        struct Launch
        {
            dbg::LaunchOptions options;
            std::string target;
        };
        // What launch() started, while it is debugged: what Restart starts again. Nothing for an attached process or a dump.
        const std::optional<Launch>& launched() const { return launched_; }
        // What "Start Debugging..." opens with, and with what it was left.
        struct LaunchRequest
        {
            CodeToolsVsix::DebugLaunchChoice choice;
            CodeToolsVsix::DebugLaunchSource source;
            std::string target;             // empty: a program that was picked
            std::vector<std::string> env;   // the target's launch settings' entries
            bool buildFirst = false;
            bool saveSettings = false;
        };
        // Query: the target to open the dialog with; unanswered, it opens with the last launch.
        newui::Delegate<DebuggerController, LaunchRequest&> onLaunchWanted;
        // A target's program is to be started as the dialog says.
        newui::Delegate<DebuggerController, const LaunchRequest&> onLaunchChosen;
        // Stopped somewhere, as the panel shows it (the steps a program takes in between don't count).
        bool paused() const { return shownState_ == dbg::SessionState::Paused; }
        // Launched, and not yet past the loader's first stop.
        bool launching() const { return debug_.passingInitialBreak(); }
        void resume();
        void stop() { debug_.stop(); }
        // Ends the session and lets go of the panel's views, while they still exist (the window is closing).
        void shutdown();
        // A short state for the status bar ("" when idle).
        std::string stateText() const;
        // The session the panels show (thread-safe; MCP's debug_* tools drive it).
        dbg::IDebugSession& session() { return debug_.session(); }

        // The stop, for Claude: why, where, the top frames and (withLocals) the selected frame's locals. Paths under
        // `folder` are made relative to it. Nothing when the program is not stopped.
        std::optional<claudepanel::ContextChips::Stop> claudeStop(bool withLocals, const std::string& folder) const;
        // The Debug panel's "Ask Claude why".
        std::function<void()> onAskClaudeWhy;
        // The program stopped (a breakpoint, a step, an exception), not its exit.
        newui::Delegate<DebuggerController, const scripting::DebugStop&> onStopped;
        // resume() let it go on; a step doesn't say so.
        newui::Delegate<DebuggerController> onContinued;
        // For who measures the program (ProgramUsageController). It is debugged from now on, whoever started or attached to it: its pid. Never for
        // one on another computer or a dump.
        newui::Delegate<DebuggerController, unsigned long> onProgramStarted;
        newui::Delegate<DebuggerController> onProgramRuns;     // after a stop, whoever let it go on
        newui::Delegate<DebuggerController> onProgramEnded;    // or is no longer debugged; once for each start
        // The last onStopped's.
        dbg::StopKind stopKind() const { return stopKind_; }
        static std::string stopReason(const dbg::StopInfo& stop);

    protected:
        void beforeDestruction() override;

    private:
        void begun(const char* what, const dbg::Result& result);   // a launch, an attach or a dump
        void followProgram(const CodeToolsVsix::DebugController::Report& report);
        void sayWhyItEnded();   // when it wasn't the program's own end
        void sayRefusal(const dbg::Result& result);   // of a step or Continue, in the status line
        dbg::Result started(const dbg::Result& result, const dbg::LaunchOptions& options, const std::string& target);
        void refreshMarks();
        void askLaunch();   // Start Debugging...
        void applySettings();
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
        dbg::SessionState shownState_ = dbg::SessionState::Idle;   // as last reported
        std::optional<Launch> launched_;
        std::optional<std::uint32_t> program_;   // as onProgramStarted said
        dbg::StopKind stopKind_ = dbg::StopKind::None;
        bool programPaused_ = false;
        newui::Button* askClaude_ = nullptr;
    };
}
