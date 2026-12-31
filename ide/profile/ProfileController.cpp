#include "ProfileController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../ExplorerController.h"
#include "../OutputController.h"
#include "../RunController.h"
#include "../WorkspaceController.h"
#include "../git/GitController.h"

#include <ProjectExplorer.h>
#include <Settings.h>

#include <build/devenv.h>

#include <newui/runloop.h>

#include <windows.h>

#include <chrono>
#include <iterator>
#include <system_error>
#include <utility>

namespace codetools
{
    using CodeToolsVsix::Settings;

    namespace
    {
        constexpr int kMostMinutes = 60;

        std::filesystem::path converter()
        {
            wchar_t buffer[MAX_PATH * 4] = {};
            ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
            return std::filesystem::path(buffer).parent_path() / "codetools_profile.exe";
        }

        // Empty: not on this computer.
        std::filesystem::path findCollector()
        {
            const std::filesystem::path studio = build::findVisualStudio();
            const std::filesystem::path file = studio / "Team Tools" / "DiagnosticsHub" / "Collector" / "VSDiagnostics.exe";
            std::error_code ec;
            return !studio.empty() && std::filesystem::exists(file, ec) ? file : std::filesystem::path();
        }
    }

    void ProfileController::bind(IdeContext& context, RunController& run, BuildController& build, WorkspaceController& workspace,
                                 ExplorerController& explorer, GitController& git)
    {
        context_ = &context;
        runs_ = &run;
        build_ = &build;
        workspace_ = &workspace;
        git_ = &git;
        connect(explorer.explorer()->onRunProduct, [this](CodeToolsVsix::ProjectExplorer&, const std::string& target, CodeToolsVsix::ProductAction action) {
            if (action != CodeToolsVsix::ProductAction::Profile)
            {
                return newui::SyncReturn::Ignored;   // RunController's
            }
            start(target);
            return newui::SyncReturn::Handled;
        });
        connect(run.onProgramSuspended, [this](RunController&, const std::filesystem::path& program, unsigned long pid) {
            record(program, pid);
            return newui::SyncReturn::Handled;
        });
        connect(run.onProgramEnded, [this](RunController&) {
            programEnded();
            return newui::SyncReturn::Ignored;
        });
        context.commands->add({ "profile.start", [this]() { start({}); }, [this]() { return stage_ == Stage::Idle; } });
        context.commands->add({ "profile.stop", [this]() {
            stage(Stage::Finishing);
            recorder_.finish();
        }, [this]() { return stage_ == Stage::Recording; } });
    }

    void ProfileController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append("profile: " + text);
    }

    void ProfileController::stage(Stage stage)
    {
        stage_ = stage;
        context_->commands->invalidate();
    }

    void ProfileController::start(const std::string& product)
    {
        if (stage_ != Stage::Idle)
        {
            say(stage_ == Stage::Finishing ? "the last profile is still being made" : program_ + " is being recorded already");
            return;
        }
        if (workspace_->privateFolder().empty())
        {
            say("open a folder first: its profiles are kept with its settings");
            return;
        }
        if (collector_.empty())
        {
            collector_ = findCollector();
        }
        if (collector_.empty())
        {
            say("profiling needs Visual Studio with its C++ tools and profiling tools on this computer: VSDiagnostics.exe was not found");
            return;
        }
        runs_->profile(product);
    }

    void ProfileController::record(const std::filesystem::path& program, unsigned long pid)
    {
        program_ = program.filename().u8string();
        store_ = ProfileStore(workspace_->privateFolder() / "profiles");
        ProfileRecorder::Job job;
        job.collector = collector_;
        job.converter = converter();
        job.pid = pid;
        job.file = store_.newFile(program, std::chrono::system_clock::now());
        job.raw = store_.raw();
        job.symbols = program.parent_path();
        job.preset = build_->session().selected();
        job.git = git_->client();
        job.limit = std::chrono::minutes(Settings::instance().getInt(Settings::kLongestProfile, 1, kMostMinutes));
        newui::RunLoop* loop = &newui::RunLoop::current();
        ProfileRecorder::Handlers handlers;
        handlers.recording = [this, loop]() { loop->post(this, [this]() { recording(); }); };   // withdrawn by shutdown()
        handlers.stopping = [this, loop](bool limit) {
            loop->post(this, [this, limit]() {
                if (limit)
                {
                    stage(Stage::Finishing);
                }
                context_->status(limit ? "that was the longest a recording gets (Options > Performance); making the profile of " + program_
                                       : "making the profile of " + program_ + "...");
            });
        };
        handlers.done = [this, loop](const ProfileRecorder::Result& result) { loop->post(this, [this, result]() { done(result); }); };
        recorder_.start(std::move(job), std::move(handlers));
        stage(Stage::Starting);
    }

    void ProfileController::recording()
    {
        if (stage_ != Stage::Starting)
        {
            return;   // ended meanwhile
        }
        if (!runs_->resumeProgram())
        {
            stage(Stage::Finishing);
            recorder_.drop();
            return;
        }
        stage(Stage::Recording);
        context_->status("recording " + program_ + ": Debug > Stop Profiling, or its end, makes the profile");
    }

    void ProfileController::programEnded()
    {
        if (stage_ == Stage::Starting)
        {
            stage(Stage::Finishing);
            recorder_.drop();   // it never ran
        }
        else if (stage_ == Stage::Recording)
        {
            stage(Stage::Finishing);
            recorder_.finish();
        }
    }

    void ProfileController::done(const ProfileRecorder::Result& result)
    {
        const bool neverRan = stage_ == Stage::Starting;
        stage(Stage::Idle);
        if (neverRan)
        {
            runs_->endSuspended();
        }
        if (!result.error.empty())
        {
            say(program_ + ": " + result.error);
            OutputController::appendProgram("== not profiled: " + result.error + " ==");
            return;
        }
        if (result.file.empty())
        {
            context_->status(program_ + " was stopped before it was recorded");
            return;
        }
        store_.tidy();
        for (const std::string& note : result.notes)
        {
            OutputController::append("profile: " + note);
        }
        // Until the Profile tab (PF-2).
        OutputController::appendProgram("== where " + program_ + " spent its CPU time ==");
        for (const std::string& line : result.report)
        {
            OutputController::appendProgram(line);
        }
        say("the profile of " + program_ + " is " + result.file.u8string());
    }

    void ProfileController::shutdown()
    {
        recorder_.abandon();
        stage_ = Stage::Idle;
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void ProfileController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
