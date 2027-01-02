#include "ProgramUsageController.h"

#include "../CommandsController.h"
#include "../DebuggerController.h"
#include "../DocumentsController.h"
#include "../OutputController.h"
#include "../RunController.h"
#include "ProgramUsageModel.h"
#include "ProgramUsagePanel.h"
#include "UsageReport.h"

#include <Settings.h>
#include <build/processtree.h>

#include <newui/dockcontroller.h>
#include <newui/layout.h>
#include <newui/panel.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

namespace codetools
{
    using CodeToolsVsix::Settings;

    namespace
    {
        constexpr int kMostReadings = 10;   // a second
        constexpr std::chrono::milliseconds kMostMarking{ 30 };   // for the lines of one tenth of a second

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

    // For one thread at a time.
    struct ProgramUsageController::Console
    {
        dbg::IDebugSession& session;
        LinePattern pattern;
        AddedLines added;

        std::vector<std::string> take()
        {
            std::vector<std::string> marked;
            for (std::string& line : added.take(session.console()))
            {
                if (pattern.matches(newui::utf8ToWide(line)))
                {
                    marked.push_back(std::move(line));
                }
            }
            return marked;
        }
    };

    void ProgramUsageController::bind(IdeContext& context, RunController& run, DebuggerController& debugger)
    {
        context_ = &context;
        runs_ = &run;
        debugger_ = &debugger;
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
        connect(panel->onMarkClicked, [this](ProgramUsagePanel&, const ProgramUsageModel::Mark& mark) {
            open(mark);
            return newui::SyncReturn::Handled;
        });

        connect(run.onProgramStarted, [this](RunController&, const std::string& name, unsigned long pid) {
            tree_.reset();
            begin(name, pid, ProgramUsageModel::How::Run, [runs = runs_]() { return runs->programUsage(); });
            return newui::SyncReturn::Ignored;
        });
        connect(run.onProgramEnded, [this](RunController&) {
            ended(ProgramUsageModel::How::Run);
            return newui::SyncReturn::Ignored;
        });
        connect(context.output->onProgramLines, [this](OutputController&, const std::wstring& lines, std::size_t first) {
            markLines(lines, first);
            return newui::SyncReturn::Ignored;
        });
        connect(debugger.onProgramStarted, [this](DebuggerController&, unsigned long pid) {
            debugged(pid);
            return newui::SyncReturn::Ignored;
        });
        connect(debugger.onProgramEnded, [this](DebuggerController&) {
            ended(ProgramUsageModel::How::Debug);
            return newui::SyncReturn::Ignored;
        });
        connect(debugger.onProgramRuns, [this](DebuggerController&) {
            if (model_->how() == ProgramUsageModel::How::Debug)
            {
                model_->resume(profile::Clock::now());
            }
            return newui::SyncReturn::Ignored;
        });
        connect(debugger.onStopped, [this](DebuggerController&, const scripting::DebugStop& stop) {
            stopped(stop);
            return newui::SyncReturn::Ignored;
        });
    }

    void ProgramUsageController::debugged(unsigned long pid)
    {
        auto tree = std::make_shared<build::ProcessTree>(pid);
        // The debugger keeps the pid from being used again for as long as it says it.
        if (tree->name().empty() || debugger_->session().snapshot().processId != pid)
        {
            return;
        }
        sampler_.stop();   // it may read the last tree
        tree_ = tree;
        begin(tree->name(), pid, ProgramUsageModel::How::Debug, [tree]() { return tree->usage(); });
    }

    void ProgramUsageController::begin(const std::string& name, unsigned long pid, ProgramUsageModel::How how, UsageReader read)
    {
        sampler_.stop();
        ++run_;
        const Settings& settings = Settings::instance();
        const int readings = settings.getInt(Settings::kPerformanceReadings, 1, kMostReadings);
        std::string error;
        pattern_ = LinePattern::of(settings.getString(Settings::kPerformanceMarks), error);
        if (!error.empty())
        {
            OutputController::append("performance: no output line is marked, the pattern in Options isn't valid: " + error);
        }
        console_ = how == ProgramUsageModel::How::Debug && pattern_ ? std::make_shared<Console>(Console{ debugger_->session(), *pattern_, AddedLines(consoleSeen_) })
                                                                    : nullptr;
        const std::shared_ptr<build::ProcessCounter> counter = settings.getBool(Settings::kPerformanceCounts) ? std::make_shared<build::ProcessCounter>() : nullptr;
        outputStarts_ = how == ProgramUsageModel::How::Run;
        outputIsMine_ = false;
        model_->begin(name, pid, profile::Clock::now(), static_cast<std::size_t>(readings) * 60 * 60, how);
        newui::RunLoop* const loop = &newui::RunLoop::current();
        sampler_.start(
            [this, loop, run = run_, read = std::move(read), counter, console = console_]() -> std::optional<profile::UsageReading> {
                if (console != nullptr)
                {
                    const profile::Clock::time_point at = profile::Clock::now();
                    for (std::string& line : console->take())
                    {
                        loop->post(this, [this, run, at, line = std::move(line)]() {
                            if (run == run_)
                            {
                                model_->addMark({ at, ProgramUsageModel::Mark::Kind::ConsoleOutput, line, {}, 0 });
                            }
                        });
                    }
                }
                const std::optional<build::ProcessUsage> usage = read();
                if (!usage)
                {
                    return std::nullopt;
                }
                profile::UsageReading reading = readingOf(*usage, profile::Clock::now());   // CPU time is what was read last
                if (counter != nullptr)
                {
                    const build::ProcessCounts counts = counter->count(*usage);
                    reading.counts = profile::UsageCounts{ static_cast<std::uint32_t>(counts.threads), static_cast<std::uint32_t>(counts.handles),
                                                           static_cast<std::uint32_t>(counts.gdiObjects), static_cast<std::uint32_t>(counts.userObjects) };
                }
                return reading;
            },
            [this, loop, run = run_](const profile::UsagePoint& point) {
                loop->post(this, [this, run, point]() {
                    if (run == run_)
                    {
                        model_->add(point);
                    }
                });
            },
            std::chrono::milliseconds(1000 / readings));
        if (settings.getBool(Settings::kPerformanceOpens))
        {
            context_->docks->showPanel("performance");
        }
    }

    void ProgramUsageController::ended(ProgramUsageModel::How how)
    {
        const bool mine = model_->how() == how && model_->state() == ProgramUsageModel::State::Running;   // else the other one was started since
        const profile::Clock::time_point at = profile::Clock::now();
        if (mine)
        {
            sampler_.stop();
            if (console_ != nullptr)
            {
                for (const std::string& line : console_->take())
                {
                    model_->addMark({ at, ProgramUsageModel::Mark::Kind::ConsoleOutput, line, {}, 0 });
                }
                console_.reset();
            }
            model_->end(at, tree_ != nullptr && tree_->running());
            tree_.reset();
        }
        if (how == ProgramUsageModel::How::Debug)
        {
            consoleSeen_ = debugger_->session().console();
        }
    }

    void ProgramUsageController::stopped(const scripting::DebugStop& stop)
    {
        if (model_->how() != ProgramUsageModel::How::Debug || model_->state() != ProgramUsageModel::State::Running)
        {
            return;
        }
        const profile::Clock::time_point at = profile::Clock::now();
        model_->pause(at);
        const dbg::StopKind kind = debugger_->stopKind();
        const bool exception = kind == dbg::StopKind::Exception || kind == dbg::StopKind::Trap;
        if (!exception && kind != dbg::StopKind::Breakpoint)
        {
            return;   // the user's own doing
        }
        std::string text = stop.reason;
        if (!stop.file.empty())
        {
            text += ", " + std::filesystem::u8path(stop.file).filename().u8string() + ":" + std::to_string(stop.line);
        }
        model_->addMark({ at, exception ? ProgramUsageModel::Mark::Kind::Exception : ProgramUsageModel::Mark::Kind::Breakpoint, text, stop.file, stop.line });
    }

    void ProgramUsageController::markLines(const std::wstring& lines, std::size_t first)
    {
        if (first == 0)
        {
            outputIsMine_ = outputStarts_;
            outputStarts_ = false;
        }
        if (!pattern_ || !outputIsMine_ || model_->how() != ProgramUsageModel::How::Run || model_->state() == ProgramUsageModel::State::None)
        {
            return;
        }
        const profile::Clock::time_point at = profile::Clock::now();
        const std::wstring ending = L"== " + newui::utf8ToWide(model_->name()) + L" ";   // codetools' own line, as the first one
        std::size_t line = first;
        for (std::size_t start = 0; start < lines.size(); ++line)
        {
            if (profile::Clock::now() - at > kMostMarking)
            {
                return;   // it prints faster than lines can be looked at
            }
            const std::size_t end = lines.find(L'\n', start);
            const std::wstring text = lines.substr(start, end == std::wstring::npos ? end : end - start);
            start = end == std::wstring::npos ? lines.size() : end + 1;
            if (line == 0 || text.compare(0, ending.size(), ending) == 0 || !pattern_->matches(text))
            {
                continue;
            }
            model_->addMark({ at, ProgramUsageModel::Mark::Kind::Output, newui::wideToUtf8(text), {}, line });
        }
    }

    void ProgramUsageController::open(const ProgramUsageModel::Mark& mark)
    {
        using Kind = ProgramUsageModel::Mark::Kind;
        if (mark.kind == Kind::Output)
        {
            context_->output->showProgramLine(mark.line);
            return;
        }
        std::error_code ignored;
        const std::filesystem::path file = std::filesystem::u8path(mark.file);
        if (mark.kind == Kind::ConsoleOutput || mark.file.empty() || !std::filesystem::exists(file, ignored))
        {
            context_->docks->showPanel("debug");
            return;
        }
        context_->documents->openAt(file.wstring(), mark.line, 1);
    }

    std::string ProgramUsageController::usageReport(std::size_t points)
    {
        return codetools::usageReport(*model_, points < kMostPoints ? points : kMostPoints);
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
