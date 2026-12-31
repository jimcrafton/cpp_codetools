#pragma once

#include "../IdeContext.h"

#include <profile/usagesampler.h>

#include <newui/controllers.h>

#include <cstdint>

namespace codetools
{
    class ProgramUsageModel;
    class RunController;

    // The Performance panel: the CPU and memory of the program RunController runs, read while it runs, whether the panel shows or not
    // (docs/profiler-plan.md, US). It listens; it starts and stops no program.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ProgramUsageController : public newui::Controller
    {
    public:
        // Adds the panel and view.performance.
        void bind(IdeContext& context, RunController& run);
        // Before the program's Process goes.
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void started(const std::string& name, unsigned long pid);
        void ended();

        IdeContext* context_ = nullptr;
        RunController* runs_ = nullptr;
        ProgramUsageModel* model_ = nullptr;   // owned (createOwned)
        std::uint64_t run_ = 0;                // counts the programs: a point of an earlier one is dropped
        profile::UsageSampler sampler_;        // its thread posts here
    };
}
