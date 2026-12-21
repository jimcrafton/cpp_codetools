#pragma once

#include "IdeContext.h"
#include "RunTarget.h"

#include <build/process.h>

#include <newui/controllers.h>

#include <cstddef>
#include <optional>
#include <string>

namespace codetools
{
    class BuildController;
    class DebuggerController;
    class WorkspaceController;

    // F5, Ctrl+F5 and Shift+F5: builds the selected target, then debugs it or runs it with its output in the Output panel's
    // Program tab. In a folder without CMake (or after --debug-exe) the "Start Debugging..." dialog's last program instead.
    // Only these commands start anything, and MCP cannot run them.
    class RunController : public newui::Controller
    {
    public:
        static constexpr std::size_t kMaxLineBytes = 64u << 10;   // a longer line of the program's output is dropped

        ~RunController() override;

        // Adds debug.continue, debug.stop, run.start and run.settings. After the other controllers' bind().
        void bind(IdeContext& context, BuildController& build, DebuggerController& debugger, WorkspaceController& workspace);
        // F5 starts the debugger's launch choice whatever the build has (--debug-exe).
        void setAlwaysLaunchChoice(bool always) { alwaysLaunchChoice_ = always; }
        // Another folder is being opened: a start still waiting for its build is dropped.
        void folderChanging() { pending_.reset(); }
        // Ends the program (the window is closing).
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        enum class Mode { Debug, Run };
        struct Pending
        {
            Mode mode = Mode::Debug;
            std::string target;                    // "all" while the targets are not known yet
            std::optional<std::size_t> firstLine;  // build::Status::firstLine of the build waited for
        };

        void begin(Mode mode);
        void beginLaunchChoice(Mode mode);
        void buildFinished(const build::Status& status);
        void launch(Mode mode, const LaunchPlan& plan);
        void runProgram(const LaunchPlan& plan);
        // A bob uefi target: under QEMU with OVMF, or why not.
        void runUefi(Mode mode, const std::string& target);
        bool bobFolder() const;
        void stop();
        bool busy() const;
        void editSettings();
        void say(const std::string& text);   // status bar and Output

        IdeContext* context_ = nullptr;
        BuildController* build_ = nullptr;
        DebuggerController* debugger_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        std::optional<Pending> pending_;
        std::string programName_;
        bool alwaysLaunchChoice_ = false;
        build::Process program_;   // last: destroyed first
    };
}
