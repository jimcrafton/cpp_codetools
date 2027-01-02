#pragma once

#include "../IdeContext.h"
#include "../WorkerThread.h"

#include <git/client.h>
#include <git/conflicts.h>
#include <git/status.h>

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/runloop.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace newui
{
    class FileWatcher;
    class StatusPane;
}

namespace remote
{
    class Agent;
}

namespace CodeToolsVsix
{
    struct ExplorerFileStates;
}

namespace codetools
{
    class ExplorerController;
    class Askpass;
    class GitModel;
    class HostFolderController;
    class WorkspaceController;

    // What the user asked git to do: commands that run one after the other until one fails.
    struct GitAction
    {
        struct Step
        {
            std::vector<std::string> args;
            std::string input;   // its stdin
        };
        std::string name;        // "Push", for messages
        std::vector<Step> steps;
        bool quiet = false;      // only a failure goes to Output (staging)
    };

    // Runs git for the open folder: finds it, follows the repository's state in the background (GitModel), the branch in the
    // status bar and the explorer's letters, and runs the user's git commands with Output saying what they were. For the copy of a
    // folder on a host, git runs there (docs/remote-host-plan.md, RH-6e), while there is a connection.
    // docs/feature-roadmap.md 35; what may run, docs/ide-mcp-security.md §7. Base: newui::Controller. Owner: the root view.
    class GitController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kRefreshDelay{ 300 };
        static constexpr std::chrono::milliseconds kFocusPoll{ 500 };
        static constexpr std::uintmax_t kMaxConflictBytes = 32u << 20;   // a larger file's markers aren't looked for
        static constexpr const char* kTrustCommand = "git.trustFolder";

        GitController();
        ~GitController() override;

        void bind(IdeContext& context, ExplorerController& explorer, WorkspaceController& workspace, HostFolderController& hostFolder);
        // The open folder, once hostFolder knows it. Empty: none.
        void setFolder(const std::string& folder);
        // Starts looking at the window's focus (needs the run loop).
        void start();
        // Ends the git processes that run, and waits for them.
        void shutdown();

        GitModel& model() const { return *model_; }
        // Null without a repository to ask. A worker may keep it: its calls fail once the folder is closed.
        const std::shared_ptr<git::Client>& client() const { return client_; }

        // The host git runs on for the open folder; empty: this computer.
        std::string hostName() const;

        // The status again, soon; many calls make one.
        void refresh();
        // The status now, put in the model, then `done` as read()'s (null: git's output says why).
        void readStatusNow(newui::Component* owner, std::function<void(const git::Output&, const git::Status*)> done);

        // `work` on the reading thread, then `done` on this one; neither when the folder is closed first. `owner`: a
        // controller of the window, which outlives this one's threads.
        template <typename Result>
        void read(newui::Component* owner, std::function<Result(git::Client&)> work, std::function<void(Result)> done)
        {
            if (client_ == nullptr)
            {
                return;
            }
            reader_.add([client = client_, loop = loop_, owner, repository = repository_, this, work = std::move(work), done = std::move(done)]() {
                auto result = std::make_shared<Result>(work(*client));
                loop->post(owner, [this, repository, result, done]() {
                    if (repository == repository_)
                    {
                        done(std::move(*result));
                    }
                });
            });
        }

        // The user's commands, one action at a time (false, said, while another runs). `done` on this thread, with git's
        // message when it failed. The status is read again first.
        bool act(GitAction action, std::function<void(bool ok, const std::string& message)> done = {});

        // The last commit changed, or how files are read (trust): what was made from committed text is out of date.
        newui::Delegate<GitController> onCommittedChanged;
        // The status was read, changed or not: the staging area may have.
        newui::Delegate<GitController> onStatusRead;
        // The branch in the status bar was clicked.
        newui::Delegate<GitController> onBranchClicked;

        void say(const std::string& message) const;   // the status bar

        // Conflicts with markers in a file as saved. For a worker.
        static std::size_t conflictsIn(git::Client& client, const std::string& relative);

    protected:
        void beforeDestruction() override;

    private:
        void setHostFolder(const std::string& folder);
        void hostChanged();
        void opened(const git::Found& found);
        void use(std::shared_ptr<git::Client> client);
        void watch(const git::Repository& repository);
        void run(GitAction action, std::function<void(bool ok, const std::string& message)> done);   // act(), when nothing keeps it from it
        // current: its folder is still open.
        void acted(const GitAction& action, bool current, bool ok, const std::string& message, const std::function<void(bool ok, const std::string& message)>& done);
        void readStatus();
        struct StatusRead
        {
            git::Output output;
            git::Status status;
            bool parsed = false;
            std::shared_ptr<const CodeToolsVsix::ExplorerFileStates> states;
            git::MergeState merge;
            std::map<std::string, std::size_t> conflicts;   // in the files git has in conflict
        };
        static StatusRead askStatus(git::Client& client);   // for a worker
        void statusRead(StatusRead now);
        void showBranch();
        void toggleTrust();
        // The repository's filters don't run: said once for each folder.
        void sayFiltersOff(const std::vector<std::string>& filters);
        void checkFocus();

        IdeContext* context_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        newui::RunLoop* loop_ = nullptr;
        GitModel* model_ = nullptr;               // owned (createOwned)
        Askpass* askpass_ = nullptr;   // owned (createOwned)
        newui::StatusPane* pane_ = nullptr;       // in the window's tree
        std::filesystem::path git_;
        bool gitLooked_ = false;
        HostFolderController* hostFolder_ = nullptr;
        std::string folder_;
        bool there_ = false;                      // folder_ is the copy of a host's
        std::shared_ptr<remote::Agent> agent_;    // git there runs through it; null: not connected
        std::shared_ptr<std::atomic<bool>> actStopped_;   // the action's: it doesn't wait for the saves any more
        std::shared_ptr<git::Client> client_;
        std::uint64_t repository_ = 0;            // counts the folders opened: answers for another are dropped
        std::unique_ptr<newui::FileWatcher> watcher_;
        bool waiting_ = false;                    // a refresh is due
        bool reading_ = false;
        bool again_ = false;
        std::chrono::milliseconds lastTook_{ 0 };
        bool focused_ = true;
        bool filtersSaid_ = false;
        std::string statusError_;                 // said last
        WorkerThread reader_;
        WorkerThread actor_;
    };
}
