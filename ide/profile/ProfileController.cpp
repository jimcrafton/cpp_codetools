#include "ProfileController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../ExplorerController.h"
#include "../OutputController.h"
#include "../DocumentsController.h"
#include "../RunController.h"
#include "../RunTarget.h"
#include "../WorkspaceController.h"
#include "../git/GitController.h"
#include "ProfileBuildDialog.h"
#include "ProfilingBuild.h"

#include <ProjectExplorer.h>
#include <Settings.h>

#include <build/bobbackend.h>
#include <build/cmakebackend.h>
#include <build/devenv.h>

#include <cmakemodel/model.h>

#include <newui/keyboard_constants.h>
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
        constexpr const char* kStoreFolder = "profiles";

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
                                 ExplorerController& explorer, GitController& git, QuickPickController& quickPick)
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
        connect(build.onRunFinished, [this](BuildController&, const build::Status&) {
            newui::RunLoop::current().post(this, [this]() { settle(); });   // after RunController, which starts the program
            return newui::SyncReturn::Ignored;
        });
        connect(run.onProgramEnded, [this](RunController&) {
            programEnded();
            return newui::SyncReturn::Ignored;
        });
        context.commands->add({ "profile.start", [this]() { start({}); }, [this]() { return stage_ == Stage::Idle; }, newui::vkF2, newui::kmAlt });
        context.commands->add({ "profile.stop", [this]() { stopRecording(); }, [this]() { return stage_ == Stage::Recording; }, newui::vkF2, newui::kmAlt | newui::kmShift });
        context.commands->add({ "profile.open", [this, &quickPick]() { quickPick.open(picker_); }, [this]() { return !workspace_->privateFolder().empty(); } });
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

    std::string ProfileController::notReady()
    {
        settle();
        if (stage_ != Stage::Idle)
        {
            return stage_ == Stage::Finishing ? "the last profile is still being made" : program_ + " is being recorded already";
        }
        if (askedRuns())
        {
            return "a program is being built to be recorded already";
        }
        if (workspace_->privateFolder().empty())
        {
            return "open a folder first: its profiles are kept with its settings";
        }
        if (collector_.empty())
        {
            collector_ = findCollector();
        }
        if (build_->buildsThere())
        {
            return "programs built on " + build_->hostName() + " can't be profiled: only those that run on this computer can" +
                   (build_->picksHost() ? ". Pick This computer in the Build Host toolbar first" : "");
        }
        if (collector_.empty())
        {
            return "profiling needs Visual Studio with its C++ tools and profiling tools on this computer: VSDiagnostics.exe was not found";
        }
        return {};
    }

    void ProfileController::start(const std::string& product)
    {
        if (const std::string why = notReady(); !why.empty())
        {
            say(why);
            return;
        }
        built_ = !product.empty() || !runs_->startsLaunchChoice();
        std::string target = product;
        if (checkBuild(target))
        {
            runs_->profile(target);
        }
    }

    unsigned long long ProfileController::startFor(const scripting::ProfileStart& start)
    {
        using scripting::HostError;
        if (const std::string why = notReady(); !why.empty())
        {
            throw HostError(why);
        }
        if (runs_->busy())
        {
            throw HostError("something runs, is debugged or is being built to start already");
        }
        const build::BuildSession& session = build_->session();
        if (session.choices().empty() || (start.target.empty() && runs_->startsLaunchChoice()))
        {
            throw HostError("the open folder has nothing to build, so there is no target to record");
        }
        std::string target = start.target.empty() ? session.selectedTarget() : start.target;
        const std::vector<build::TargetInfo> targets = session.targets();
        std::string error;
        if (!targets.empty() && !pickRunTarget(targets, target, error))
        {
            throw HostError(error);
        }
        if (target.empty())
        {
            target = "all";   // the only program, as RunController has it
        }
        const Build build = buildOf(target);
        if (!start.anyway && !(build.fast && build.symbols))
        {
            std::string what = profileNote(build.fast, build.symbols) + ". ";
            const std::shared_ptr<build::CMakeBackend> cmake = session.cmakeBackend();
            const std::optional<ProfilingPreset> found = cmake ? findProfilingPreset(cmake->presets(), session.selected()) : std::nullopt;
            what += found ? "The preset " + found->id + " is optimized and has symbols: select it first (its first build is a full one)"
                          : "The user can add a profiling preset with Debug > Profile";
            throw HostError(what + ", or set anyway to record this build");
        }
        built_ = true;
        ask(start.client);
        asked_->waits = true;
        asked_->quiet = true;
        runs_->profile(target);
        settle();
        if (!askedRuns())
        {
            throw HostError(asked_->recording.error);
        }
        return asked_->recording.id;
    }

    void ProfileController::ask(bool client)
    {
        asked_.emplace();
        asked_->recording.id = ++lastId_;
        asked_->recording.running = true;
        asked_->recording.client = client;
    }

    void ProfileController::settle()
    {
        if (askedRuns() && asked_->waits && !runs_->starting())
        {
            const std::string& why = runs_->notStarted();
            endAsked(why.empty() ? "it was not started" : why);
        }
    }

    void ProfileController::endAsked(const std::string& error, const std::filesystem::path& file)
    {
        if (!askedRuns())
        {
            return;
        }
        scripting::ProfileRecording& recording = asked_->recording;
        recording.running = false;
        recording.state = error.empty() ? "done" : "failed";
        recording.error = error;
        recording.profile = file.stem().u8string();
    }

    void ProfileController::stopRecording()
    {
        settle();
        if (stage_ == Stage::Recording)
        {
            stage(Stage::Finishing);
            recorder_.finish();
        }
        else if (stage_ == Stage::Starting)
        {
            runs_->endSuspended();   // programEnded() drops the recording
        }
        else if (askedRuns() && asked_->waits)
        {
            runs_->cancelStart();
            settle();
        }
    }

    scripting::ProfileRecording ProfileController::recordingOf(unsigned long long id)
    {
        settle();
        if (id != 0 && (!asked_ || asked_->recording.id != id))
        {
            throw scripting::HostError("there is no such recording any more");
        }
        scripting::ProfileRecording recording = asked_ ? asked_->recording : scripting::ProfileRecording();
        if (recording.running)
        {
            recording.state = asked_->waits               ? "building"
                              : stage_ == Stage::Starting  ? "starting"
                              : stage_ == Stage::Recording ? "recording"
                                                           : "finishing";
        }
        return recording;
    }

    bool ProfileController::optimized() const
    {
        const build::BuildSession& session = build_->session();
        if (const std::shared_ptr<build::CMakeBackend> cmake = session.cmakeBackend())
        {
            const std::shared_ptr<const cmakemodel::Model> model = cmake->model();   // knows a build type that CMakeLists.txt sets
            return optimizedConfiguration(model ? model->configuration : build::configurationOf(cmake->presets(), session.selected()));
        }
        if (const auto bob = std::dynamic_pointer_cast<build::BobBackend>(session.backend()))
        {
            const build::bob::Project project = bob->project();
            const build::bob::Profile* profile = project.profile(session.selected());
            return profile == nullptr || optimizedFlags(profile->flags);
        }
        return true;
    }

    ProfileController::Build ProfileController::buildOf(std::string& product) const
    {
        const build::BuildSession& session = build_->session();
        Build build;
        std::string unused;
        const std::optional<build::TargetInfo> target = pickRunTarget(session.targets(), product.empty() ? session.selectedTarget() : product, unused);
        if (target)   // without symbols only if it was built before without
        {
            product = target->name;
            std::error_code ec;
            const std::filesystem::path program = std::filesystem::u8path(target->artifact);
            build.symbols = !std::filesystem::exists(program, ec) || hasPdb(program);
        }
        build.fast = optimized();
        return build;
    }

    bool ProfileController::checkBuild(std::string& product)
    {
        const build::BuildSession& session = build_->session();
        const std::shared_ptr<build::CMakeBackend> cmake = session.cmakeBackend();
        if (!built_ || !cmake || runs_->busy())
        {
            return true;   // nothing to offer, or RunController says why nothing starts
        }
        const auto [fast, symbols] = buildOf(product);
        if (fast && symbols)
        {
            return true;
        }
        const build::Presets presets = cmake->presets();
        const std::optional<ProfilingPreset> found = findProfilingPreset(presets, session.selected());
        const std::string after = " It becomes the selected preset, and its first build is a full one.";
        std::string problem = profileNote(fast, symbols);
        problem[0] = static_cast<char>(problem[0] - 'a' + 'A');
        ProfileBuildDialog dialog;
        if (found)
        {
            dialog.setContext(problem + ".", "The preset \"" + found->displayName + "\" is optimized and has symbols." + after, "Use That Preset");
        }
        else if (canAddProfilingPreset(presets, session.selected()))
        {
            dialog.setContext(problem + ".", "A profiling preset is this one, but Release and with symbols, in a build folder of its own. It is added to "
                              "CMakeUserPresets.json, your own presets, which usually isn't committed." + after, "Add Profiling Preset");
        }
        else
        {
            dialog.setContext(problem + ".", "Build it optimized and with symbols for a profile you can rely on.", {});
        }
        dialog.showModal(context_->frame);
        if (dialog.answer() == ProfileBuildDialog::Answer::Preset)
        {
            return switchPreset(found ? found->id : std::string());
        }
        return dialog.answer() == ProfileBuildDialog::Answer::Anyway;
    }

    bool ProfileController::switchPreset(const std::string& use)
    {
        build::BuildSession& session = build_->session();
        std::string id = use;
        if (id.empty())
        {
            context_->documents->saveAll();   // CMakeUserPresets.json may be open
            std::string error;
            const std::optional<ProfilingPreset> added =
                addProfilingPreset(build::loadPresets(session.folder()), session.selected(), error);
            if (!added)
            {
                say("no preset was added: " + error);
                return false;
            }
            id = added->id;
            session.setFolder(session.folder());   // reads the presets again
            say("added the preset " + id + " to CMakeUserPresets.json");
        }
        if (!build_->select(id))
        {
            say("the preset " + id + " can't be selected now");
            return false;
        }
        return true;
    }

    void ProfileController::record(const std::filesystem::path& program, unsigned long pid)
    {
        program_ = program.filename().u8string();
        if (!askedRuns())
        {
            ask(false);   // the user's
        }
        asked_->waits = false;
        asked_->recording.program = program_;
        store_ = ProfileStore(workspace_->privateFolder() / kStoreFolder);
        ProfileRecorder::Job job;
        job.collector = collector_;
        job.converter = converter();
        job.pid = pid;
        job.file = store_.newFile(program, std::chrono::system_clock::now());
        job.raw = store_.raw();
        job.symbols = program.parent_path();
        job.preset = built_ ? build_->session().selected() : std::string();
        job.note = profileNote(!built_ || optimized(), hasPdb(program));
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
            endAsked(result.error);
            return;
        }
        if (result.file.empty())
        {
            context_->status(program_ + " was stopped before it was recorded");
            endAsked(program_ + " was stopped before it was recorded");
            return;
        }
        store_.tidy();
        for (const std::string& note : result.notes)
        {
            OutputController::append("profile: " + note);
        }
        say("the profile of " + program_ + " is " + result.file.u8string());
        endAsked({}, result.file);
        if (asked_ && asked_->quiet)
        {
            context_->documents->openInBackground(result.file.wstring());
            return;
        }
        open(result.file);
    }

    std::vector<std::filesystem::path> ProfileController::kept() const
    {
        const std::filesystem::path folder = workspace_->privateFolder();
        return folder.empty() ? std::vector<std::filesystem::path>() : ProfileStore(folder / kStoreFolder).files();
    }

    void ProfileController::open(const std::filesystem::path& file)
    {
        context_->documents->open(file.wstring());
    }

    void ProfilePicker::start(QuickPickModel& model)
    {
        std::vector<QuickPickItem> items;
        for (const std::filesystem::path& file : owner_.kept())
        {
            // "2026-12-30 14-05-09 tiny", as ProfileStore names them.
            constexpr std::size_t kDate = 10;
            constexpr std::size_t kTime = 8;
            const std::string name = file.stem().u8string();
            QuickPickItem item;
            item.text = name.substr(kDate + kTime + 2);
            std::string time = name.substr(kDate + 1, kTime);
            time[2] = time[5] = ':';
            item.detail = name.substr(0, kDate) + " " + time;
            item.kind = "file";
            item.id = file.u8string();
            items.push_back(std::move(item));
        }
        if (items.empty())
        {
            model.setNote("No profile is kept for this folder: Debug > Profile makes one");
        }
        model.add(std::move(items));
    }

    void ProfilePicker::picked(const QuickPickItem& item)
    {
        owner_.open(std::filesystem::u8path(item.id));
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
