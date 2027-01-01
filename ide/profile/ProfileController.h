#pragma once

#include "../IdeContext.h"
#include "../QuickPickController.h"
#include "ProfileRecorder.h"
#include "ProfileStore.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    class BuildController;
    class ExplorerController;
    class GitController;
    class RunController;
    class WorkspaceController;

    class ProfileController;

    // The profiles kept for the open folder in a quick pick, newest first. Plain: ProfileController's own member.
    class ProfilePicker : public QuickPickProvider
    {
    public:
        explicit ProfilePicker(ProfileController& owner) : owner_(owner) {}
        std::string placeholder() const override { return "Open a profile"; }
        void start(QuickPickModel& model) override;
        void picked(const QuickPickItem& item) override;

    private:
        ProfileController& owner_;
    };

    // Debug > Profile, and Profile in the Products tab: builds a program, records its CPU use from its first instruction and keeps that as a
    // .ctprofile, which opens as a tab (docs/profiler-plan.md). RunController builds, starts and ends the program. MCP can't run
    // these commands: it and scripts come through startFor(), which opens no dialog.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ProfileController : public newui::Controller
    {
    public:
        ProfileController() : picker_(*this) {}

        // Adds profile.start, profile.stop and profile.open.
        void bind(IdeContext& context, RunController& run, BuildController& build, WorkspaceController& workspace, ExplorerController& explorer,
                  GitController& git, QuickPickController& quickPick);
        std::vector<std::filesystem::path> kept() const;   // the open folder's profiles, newest first
        void open(const std::filesystem::path& file);
        // scripting::ProfileHost's. startFor throws HostError.
        unsigned long long startFor(const scripting::ProfileStart& start);
        void stopRecording();
        scripting::ProfileRecording recordingOf(unsigned long long id);
        // The window is closing: drops what is being recorded. Before the program's Process goes.
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        enum class Stage { Idle, Starting, Recording, Finishing };

        // One that startFor() was asked for, or the user's once its program is there. The last one stays.
        struct Asked
        {
            scripting::ProfileRecording recording;
            bool waits = false;   // for its build: no program yet
            bool quiet = false;   // startFor()'s: the user may be busy with something else when it is done
        };
        // What the build is like that a program comes from. True too when nothing is known.
        struct Build
        {
            bool fast = true;
            bool symbols = true;
        };

        // `product`: that target; "" for the selected one.
        void start(const std::string& product);
        std::string notReady();   // why nothing can be recorded now; empty: it can
        Build buildOf(std::string& product) const;   // which becomes the target's name when it is known
        // Sees whether the build it waits for ended, or was given up, without a program.
        void settle();
        void endAsked(const std::string& error, const std::filesystem::path& file = {});
        void ask(bool client);
        bool askedRuns() const { return asked_ && asked_->recording.running; }
        // Asks first when the build would mislead. False: the user doesn't want it. `product` becomes the target's name when it is known.
        bool checkBuild(std::string& product);
        // Selects the preset `use` names, or adds one. False, said why, when it can't.
        bool switchPreset(const std::string& use);
        bool optimized() const;   // the selected build; true too when nothing is known
        void record(const std::filesystem::path& program, unsigned long pid);   // which waits to be resumed
        void recording();
        void programEnded();
        void done(const ProfileRecorder::Result& result);
        void stage(Stage stage);
        void say(const std::string& text);   // status bar and Output

        IdeContext* context_ = nullptr;
        RunController* runs_ = nullptr;
        BuildController* build_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        GitController* git_ = nullptr;
        ProfilePicker picker_;
        std::filesystem::path collector_;   // VSDiagnostics.exe, once found
        std::string program_;               // its file name
        bool built_ = false;                // it is one of the open folder's targets
        Stage stage_ = Stage::Idle;
        std::optional<Asked> asked_;
        unsigned long long lastId_ = 0;
        ProfileStore store_;                // the folder's that was open at the start
        ProfileRecorder recorder_;          // its thread posts here
    };
}
