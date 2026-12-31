#include "ProgramUsageController.h"

#include "../CommandsController.h"
#include "../RunController.h"
#include "ProgramUsageModel.h"
#include "ProgramUsagePanel.h"

#include <Settings.h>

#include <newui/dockcontroller.h>
#include <newui/layout.h>
#include <newui/panel.h>
#include <newui/runloop.h>

#include <chrono>
#include <optional>

namespace codetools
{
    using CodeToolsVsix::Settings;

    namespace
    {
        constexpr int kMostReadings = 10;   // a second

        profile::UsageReading readingOf(const build::ProcessUsage& usage, profile::Clock::time_point at)
        {
            profile::UsageReading reading;
            reading.at = at;
            reading.cpuTime = usage.cpuTime;
            reading.privateBytes = usage.privateBytes;
            reading.workingSet = usage.workingSet;
            for (const build::ProcessUsage::Entry& entry : usage.processes)
            {
                profile::UsageReading::Process process;
                process.pid = entry.pid;
                process.startTime = entry.creationTime;
                process.name = entry.name;
                process.cpuTime = entry.cpuTime;
                process.privateBytes = entry.privateBytes;
                process.workingSet = entry.workingSet;
                reading.processes.push_back(std::move(process));
            }
            return reading;
        }
    }

    void ProgramUsageController::bind(IdeContext& context, RunController& run)
    {
        context_ = &context;
        runs_ = &run;
        model_ = createOwned<ProgramUsageModel>();
        auto* dockPanel = new newui::Panel("performance", "Performance", newui::PanelBody::Fill);
        auto* panel = new ProgramUsagePanel(*model_);
        panel->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        dockPanel->body().addChild(panel);
        newui::PanelSpec spec;
        spec.id = "performance";
        spec.title = "Performance";
        spec.side = newui::DockSide::Bottom;
        spec.panel = dockPanel;
        context.docks->add(spec);
        context.commands->add(mcpSafe({"view.performance", [this]() { context_->docks->showPanel("performance"); }}));

        connect(run.onProgramStarted, [this](RunController&, const std::string& name, unsigned long pid) {
            started(name, pid);
            return newui::SyncReturn::Ignored;
        });
        connect(run.onProgramEnded, [this](RunController&) {
            ended();
            return newui::SyncReturn::Ignored;
        });
    }

    void ProgramUsageController::started(const std::string& name, unsigned long pid)
    {
        sampler_.stop();
        ++run_;
        const int readings = Settings::instance().getInt(Settings::kPerformanceReadings, 1, kMostReadings);
        model_->begin(name, pid, profile::Clock::now(), static_cast<std::size_t>(readings) * 60 * 60);
        sampler_.start(
            [runs = runs_]() -> std::optional<profile::UsageReading> {
                const std::optional<build::ProcessUsage> usage = runs->programUsage();
                if (!usage)
                {
                    return std::nullopt;
                }
                return readingOf(*usage, profile::Clock::now());   // CPU time is what usage() reads last
            },
            [this, loop = &newui::RunLoop::current(), run = run_](const profile::UsagePoint& point) {
                loop->post(this, [this, run, point]() {
                    if (run == run_)
                    {
                        model_->add(point);
                    }
                });
            },
            std::chrono::milliseconds(1000 / readings));
    }

    void ProgramUsageController::ended()
    {
        sampler_.stop();
        model_->end(profile::Clock::now());
    }

    void ProgramUsageController::shutdown()
    {
        sampler_.stop();
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void ProgramUsageController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
