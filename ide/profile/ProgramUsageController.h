#pragma once

#include "../IdeContext.h"

#include "OutputMarks.h"
#include "ProgramUsageModel.h"

#include <profile/usagesampler.h>
#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace build
{
    class ProcessTree;
    struct ProcessUsage;
}

namespace codetools
{
    class DebuggerController;
    class RunController;

    // The Performance panel: the CPU and memory of the program RunController or the debugger runs, the one started last, read while it runs,
    // whether the panel shows or not (docs/profiler-plan.md, US). It listens; it starts and stops no program.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ProgramUsageController : public newui::Controller, public scripting::UsageHost
    {
    public:
        // Adds the panel and view.performance.
        void bind(IdeContext& context, RunController& run, DebuggerController& debugger);
        // Before the program's Process and the debugger's session go.
        void shutdown();

        std::string usageReport(std::size_t points) override;

    protected:
        void beforeDestruction() override;

    private:
        // What the sampler's thread reads besides the numbers: the debugger's console, for marks.
        struct Console;
        using UsageReader = std::function<std::optional<build::ProcessUsage>()>;   // the sampler's thread

        void debugged(unsigned long pid);
        void begin(const std::string& name, unsigned long pid, ProgramUsageModel::How how, UsageReader read);
        void ended(ProgramUsageModel::How how);
        void stopped(const scripting::DebugStop& stop);
        void markLines(const std::wstring& lines, std::size_t first);
        void open(const ProgramUsageModel::Mark& mark);

        IdeContext* context_ = nullptr;
        RunController* runs_ = nullptr;
        DebuggerController* debugger_ = nullptr;
        ProgramUsageModel* model_ = nullptr;   // owned (createOwned)
        std::uint64_t run_ = 0;                // counts the programs: a point of an earlier one is dropped
        std::shared_ptr<build::ProcessTree> tree_;   // the debugged program; the sampler's while it runs
        std::shared_ptr<Console> console_;           // the same
        std::string consoleSeen_;                    // the debugger's console when the last program ended
        std::optional<LinePattern> pattern_;
        bool outputStarts_ = false;    // the next command line in Output's Program tab is this program's; a program on a host has one too
        bool outputIsMine_ = false;
        profile::UsageSampler sampler_;        // its thread posts here
    };
}
