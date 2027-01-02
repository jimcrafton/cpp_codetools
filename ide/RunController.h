#pragma once

#include "DebuggerController.h"
#include "IdeContext.h"
#include "RunTarget.h"

#include <ProjectExplorer.h>

#include <build/process.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace codetools
{
    class BuildController;
    class ExplorerController;
    class HostWorkController;
    class WorkspaceController;

    // F5, Ctrl+F5 and Shift+F5: builds the selected target, then debugs it or runs it with its output in the Output panel's
    // Program tab. In a folder without CMake (or after --debug-exe) the "Start Debugging..." dialog's last program instead.
    // The Products tab starts, builds and sets up one product the same way, whatever target is selected.
    // Run on Host builds a CMake project on the connected host and runs it there; a program for Linux built here is sent instead. A program for Linux, built here or on the host, is started there by
    // F5 and Ctrl+F5 too; a script can't do that.
    // profile() is Ctrl+F5 with a program that waits before its first instruction (ProfileController); only on this computer.
    // Only these commands, the Products tab, a script's startDebugging and ProfileController start anything. MCP cannot run the commands.
    class RunController : public newui::Controller
    {
    public:
        static constexpr std::size_t kMaxLineBytes = 64u << 10;   // a longer line of the program's output is dropped

        ~RunController() override;

        // Adds debug.continue, debug.stop, debug.restart, run.start, run.host and run.settings. After the other controllers' bind().
        void bind(IdeContext& context, BuildController& build, DebuggerController& debugger, WorkspaceController& workspace,
                  ExplorerController& explorer, HostWorkController& hostWork);
        // F5 starts the debugger's launch choice whatever the build has (--debug-exe).
        void setAlwaysLaunchChoice(bool always) { alwaysLaunchChoice_ = always; }
        // F5 for a script, without its dialog: false, and why, when nothing starts.
        bool startDebugging(std::string& error);
        // F5 or Ctrl+F5 waits for its build.
        bool starting() const { return pending_.has_value(); }
        // Why the last start started nothing; empty when it did, or still may.
        const std::string& notStarted() const { return notStarted_; }
        // A program was started without the debugger, on this computer; its file name and pid (0: it has ended already). Main thread.
        newui::Delegate<RunController, const std::string&, unsigned long> onProgramStarted;
        // Builds and starts a program as Ctrl+F5 does (`product`: that target, "" for the selected one), but it runs nothing yet: its exe and
        // pid. resumeProgram() lets it run, and onProgramStarted comes then; endSuspended() ends it. Main thread.
        void profile(const std::string& product) { begin(Mode::Profile, product); }
        newui::Delegate<RunController, const std::filesystem::path&, unsigned long> onProgramSuspended;
        bool resumeProgram();   // false: none waits
        // Something runs, or waits for its build: nothing else is started.
        bool busy() const;
        // What runs or is debugged now, for the status bar: "Running app.exe", "Paused: app.exe"; empty when nothing does.
        std::string activity() const;
        // Without a target named, what starts is the "Start Debugging..." dialog's last program, not one that is built.
        bool startsLaunchChoice() const;
        void endSuspended();
        // It ended, or is about to be ended because this goes: once for each start, also of one that never ran, and before the next one.
        // Main thread.
        newui::Delegate<RunController> onProgramEnded;
        // What it and everything it started use now; nullopt when it isn't running. Any thread, until onProgramEnded.
        std::optional<build::ProcessUsage> programUsage() const { return program_.usage(); }
        // Shift+F5.
        void stop();
        // Ends the wait for a build, and that build; what runs goes on.
        void cancelStart();
        // Another folder is being opened: a start still waiting for its build is dropped.
        void folderChanging() { dropStart("another folder was opened"); }
        // Ends the program (the window is closing).
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        enum class Mode { Debug, Run, Host, Profile };
        struct Pending
        {
            Mode mode = Mode::Debug;
            bool byUser = true;                    // not a script: it may start something on a host
            std::string target;                    // "all" while the targets are not known yet
            std::optional<std::size_t> firstLine;  // build::Status::firstLine of the build waited for
            std::optional<dbg::LaunchOptions> once;   // Start Debugging...'s, instead of the target's launch settings
        };

        // `product`: that target; "" for the selected one.
        void begin(Mode mode, const std::string& product = {}, bool byUser = true);
        void runProduct(const std::string& target, CodeToolsVsix::ProductAction action);
        // Start Debugging...: what it opens with, and what it was left with.
        bool fillLaunch(DebuggerController::LaunchRequest& request) const;
        void launchOnce(const DebuggerController::LaunchRequest& request);
        // Builds `target` ("all" while the targets are not known yet), then starts it.
        void beginTarget(Mode mode, const std::string& target, std::optional<dbg::LaunchOptions> once = std::nullopt, bool byUser = true);
        // Says why nothing can be started on the host now.
        bool hostReady();
        // Before Run on Host: a CMake project is built there, unless `built`, its program here, is one for Linux. False, and said: it can't be.
        bool buildThere(const std::filesystem::path& built);
        // Ends what is debugged and starts it again: built first if it was then.
        void restart();
        void beginLaunchChoice(Mode mode);
        void buildFinished(const build::Status& status);
        void launch(Mode mode, const LaunchPlan& plan, const std::string& target, bool byUser = true);
        void runProgram(const LaunchPlan& plan, bool suspended = false);
        void programStarted();
        // The Performance panel is what the user looks at, where Output would cover it.
        bool watchingUsage() const;
        void programEnded();   // says so, unless that was done
        void runOnHost(Mode mode, const LaunchPlan& plan, const std::string& target);
        void runBuiltThere(Mode mode, const build::TargetInfo& target);
        // A bob uefi target: under QEMU with OVMF, or why not.
        void runUefi(Mode mode, const std::string& target);
        bool bobFolder() const;
        void dropStart(const char* why);
        void warnWithoutSymbols(const std::filesystem::path& exe);
        void editSettings(const std::string& product);
        void say(const std::string& text);   // status bar and Output

        IdeContext* context_ = nullptr;
        BuildController* build_ = nullptr;
        DebuggerController* debugger_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        HostWorkController* hostWork_ = nullptr;
        std::optional<Pending> pending_;
        std::string notStarted_;
        std::string programName_;
        std::uint64_t programRun_ = 0;   // counts the starts: an end posted by an earlier one is dropped
        bool backToUsage_ = false;       // it was when the start was asked for: the program's start goes back to it
        bool programOpen_ = false;       // started (or suspended) was said, ended not yet
        bool programWaits_ = false;      // it is suspended
        std::atomic<std::chrono::steady_clock::time_point> programSince_{ std::chrono::steady_clock::time_point() };   // it runs; read when it ends
        bool alwaysLaunchChoice_ = false;
        build::Process program_;   // last: destroyed first
    };
}
