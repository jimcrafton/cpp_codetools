#pragma once

#include "../IdeContext.h"
#include "../WorkerThread.h"
#include "ProfileHeat.h"
#include "ProfileModel.h"

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace git
{
    class Client;
}

namespace newui
{
    class RunLoop;
}

namespace CodeToolsVsix
{
    class CppEditor;
    class EditorNotice;
}

namespace codetools
{
    class GitController;
    class ProfileEditor;
    class ProfileTip;

    // A profile on the code, in the open editors: a strip and a percentage in the margin beside the lines and loops that cost most, and
    // ticks in the overview strip. The profile is the one whose tab was in front last, with the time that is selected there; without a
    // Profile tab there is no heat. Lines are followed through edits, and one that was changed has none. The numbers are worked out on a
    // thread, a few times a second at most. Base: newui::Controller. Owner: the root view (createOwned).
    class ProfileHeatController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::size_t kMostText = 32u << 20;   // characters; a longer text gets no heat
        static constexpr int kRest = 3;                       // how many times as long as the last count took, until the next

        // Adds profile.heat.
        void bind(IdeContext& context, GitController& git);
        void start();
        void shutdown();

        // profile.heat: the user wants the heat shown or not, which is a setting (Settings::kProfileHeat).
        newui::Delegate<ProfileHeatController, bool> onShowAsked;

    protected:
        void beforeDestruction() override;

    private:
        using Clock = std::chrono::steady_clock;

        // One way to look at a profile; its tree is made by the first count, on the worker, which alone uses it.
        struct Tree
        {
            std::unique_ptr<const profile::CallTree> tree;
        };
        // What the heat is of. A new one for each change in the profile's tab.
        struct Question
        {
            std::shared_ptr<const profile::Profile> profile;
            std::string name;                 // the file's
            std::filesystem::path kept;       // ProfileStore::sourcesOf()
            bool hideSystem = false;
            profile::Selection selection;
            std::size_t samples = 0;          // in the selection
            std::shared_ptr<Tree> tree;
            std::atomic<bool> cancelled{ false };
        };
        // The texts a file was compiled from, looked for once. On the worker only.
        struct Compiled
        {
            bool looked = false;
            std::map<std::uint32_t, std::wstring> texts;   // by Profile::files; without those that weren't found
        };
        struct Tracked
        {
            std::string path;                 // as its tab has it
            std::shared_ptr<const profile::Profile> profile;   // what `files` and `compiled` are of
            std::vector<std::uint32_t> files;
            std::shared_ptr<Compiled> compiled;
            std::shared_ptr<git::Client> git;   // it was looked for with
            std::shared_ptr<const Question> question;   // what `cost` answers; null: nothing yet
            std::uint64_t version = 0;        // the text it is of
            SourceCost cost;
            bool counting = false;
            Clock::time_point next{};         // no count before this
            bool shown = false;               // there are marks
            bool noticeHidden = false;        // by its button
            ProfileTip* tip = nullptr;        // the text control's
            CodeToolsVsix::EditorNotice* notice = nullptr;   // the editor's; null until there is something to say
            std::vector<newui::ScopedConnection> connections;
        };

        static constexpr std::size_t kPointerConnections = 3;   // hook()'s; after them the notice's

        void poll();
        // The profile tab the heat is of; null: none.
        ProfileEditor* source();
        void ask();   // question_ from it
        void hook(CodeToolsVsix::CppEditor& editor, const std::string& path);
        void follow(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void count(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void show(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void clear(CodeToolsVsix::CppEditor& editor, Tracked& tracked);
        void say(CodeToolsVsix::CppEditor& editor, Tracked& tracked, bool lost);
        // The editor's, if its tab is still there.
        Tracked* trackedAt(CodeToolsVsix::CppEditor* editor, const std::string& path);

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        // The profile tabs, the one that was in front last at the end. Compared with the open ones before they are used.
        std::vector<std::pair<ProfileEditor*, std::wstring>> sources_;
        std::shared_ptr<Question> question_;
        std::size_t questionNumbers_ = 0;     // ProfileModel::numbersId() of it
        ProfileFiles files_;                  // its profile's
        std::map<CodeToolsVsix::CppEditor*, Tracked> tracked_;
        WorkerThread worker_;
    };
}
