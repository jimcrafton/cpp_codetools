#pragma once

#include "../IdeContext.h"
#include "../WorkerThread.h"
#include "ProfileCode.h"
#include "ProfileHeat.h"
#include "ProfileModel.h"

#include <newui/controllers.h>
#include <newui/text.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace git
{
    class Client;
}

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    class ExplorerController;
    class GitController;
    class ProfileEditor;

    // The open profiles on the code: tells each Profile tab which functions are of one template and what the loops of its picked function cost,
    // and the files for its code map; says what a declaration cost when the pointer rests on its name, and goes to a line of a profile where that is now. The declarations are the
    // project index's; they are looked for again when it reads one of the files anew. Files, git and counting are on a thread.
    // Base: newui::Controller. Owner: the root view (createOwned).
    class ProfileCodeController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };
        static constexpr std::chrono::milliseconds kLookAgain{ 2000 };   // the least time between two looks at the index
        static constexpr int kRest = 3;   // how many times as long as the last work took, until the next

        void bind(IdeContext& context, ExplorerController& explorer, GitController& git);
        void start();
        void shutdown();

        // The Profile tab that was in front last; null: none is open.
        ProfileEditor* lastProfile();
        // What the declaration cost in that profile, for a tooltip. "" when it isn't known, or has no samples.
        std::string costOf(const std::string& usr) const;
        // `line` of a file of `profile`, a path, as it was compiled: opens it where that line is now, or says why it can't.
        void open(const std::wstring& profile, const profile::Profile::SourceFile& file, std::size_t line);
        // The C++ texts in the editors, tabs or hidden, by path.
        std::vector<std::pair<std::string, newui::text::PieceTree>> textsInEditors() const;

    protected:
        void beforeDestruction() override;

    private:
        using Clock = std::chrono::steady_clock;

        // The call trees with inlined functions on their own. On the worker only.
        struct Trees
        {
            std::map<bool, std::unique_ptr<const profile::CallTree>> byHidden;   // Options::hideSystem
            const profile::CallTree& of(const profile::Profile& profile, bool hideSystem);
        };
        // What the pointer's text is from.
        struct Costs
        {
            std::size_t numbers = 0;   // ProfileModel::numbersId()
            std::shared_ptr<const ProfileDeclarations> declarations;
            std::vector<DeclarationCost> costs;   // by them
            std::map<std::string, std::uint32_t> byUsr;
            std::size_t samples = 0;
            bool part = false;         // of the time
        };
        // The question the hot loops answer.
        struct LoopsOf
        {
            std::size_t numbers = 0;
            std::optional<std::uint32_t> function;
            std::shared_ptr<const ProfileDeclarations> declarations;
            std::uint64_t version = 0;                  // of the text in an editor; 0: the file's
            std::filesystem::file_time_type written{};  // then
            bool operator==(const LoopsOf& other) const;
        };
        struct Tracked
        {
            std::wstring path;
            std::shared_ptr<const profile::Profile> profile;   // what all of this is of
            SourcePlaces places;
            ProfileFiles files;
            std::shared_ptr<Trees> trees;
            std::shared_ptr<const cpptools::IndexSnapshot> index;   // `declarations` are from
            std::shared_ptr<const ProfileDeclarations> declarations;
            bool looking = false;
            int behind = 0;            // looks in a row that found the index reading another text than there is
            Clock::time_point nextLook{};
            std::optional<Costs> costs;
            bool pricing = false;
            std::optional<LoopsOf> loops;   // asked last
            bool counting = false;
            Clock::time_point nextCount{};
            std::shared_ptr<const cpptools::IndexSnapshot> mapIndex;   // the code map's files are from; null: no index
            bool mapped = false;
            bool mapping = false;
            Clock::time_point nextMap{};
        };

        void poll();
        void follow(ProfileEditor& editor, Tracked& tracked);
        void look(ProfileEditor& editor, Tracked& tracked, std::shared_ptr<const cpptools::IndexSnapshot> index);
        void price(ProfileEditor& editor, Tracked& tracked);
        void countLoops(ProfileEditor& editor, Tracked& tracked);
        void findMapFiles(ProfileEditor& editor, Tracked& tracked);
        // The editor's, if its tab is still there with that profile.
        Tracked* trackedAt(ProfileEditor* editor, const std::shared_ptr<const profile::Profile>& profile);
        static constexpr int kMostBehind = 5;   // after so many, what can be told is taken
        // Those of files of the profile: by Profile::files.
        std::map<std::uint32_t, newui::text::PieceTree> textsInEditors(const Tracked& tracked) const;
        // The text of a file in its editor; nullopt when none is open.
        std::optional<std::pair<newui::text::PieceTree, std::uint64_t>> textInEditor(const std::string& path) const;   // and its version
        // Whether it reads one of the profile's files otherwise than `before`.
        static bool changed(const profile::Profile& profile, const cpptools::IndexSnapshot& before, const cpptools::IndexSnapshot& now);

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        GitController* git_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        // The profile tabs, the one that was in front last at the end. Compared with the open ones before they are used.
        std::vector<std::pair<ProfileEditor*, std::wstring>> order_;
        std::map<ProfileEditor*, Tracked> tracked_;
        std::shared_ptr<std::atomic<bool>> stopped_ = std::make_shared<std::atomic<bool>>(false);
        LineCounts lineCounts_;   // on the worker only
        WorkerThread worker_;
        WorkerThread opener_;   // a click doesn't wait for the others
    };
}
