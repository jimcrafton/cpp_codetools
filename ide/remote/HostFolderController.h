#pragma once

#include "../IdeContext.h"
#include "../QuickPickController.h"

#include <remote/agent.h>
#include <remote/copy.h>
#include <remote/folder.h>
#include <remote/savegate.h>

#include <newui/controllers.h>
#include <newui/delegate.h>
#include <newui/filewatcher.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace codetools
{
    class ExplorerController;
    class HostsController;
    class WorkspaceController;

    // File > Open Folder on Host, and the open folder when it is the copy of one (docs/remote-host-plan.md, RH-6): copies it here, and sends every
    // change of the copy, whoever made it. Without a connection the changes wait. Only the user opens one, and says once that codetools may save
    // into it. Base: newui::Controller. Owner: the root view (createOwned).
    class HostFolderController : public newui::Controller, private QuickPickProvider
    {
    public:
        static constexpr std::chrono::milliseconds kDebounce{ 200 };
        static constexpr std::chrono::milliseconds kProgressEvery{ 100 };
        static constexpr std::chrono::seconds kCloseWait{ 10 };   // for what is still to be sent
        static constexpr std::size_t kMaxNamed = 20;              // files in Output, of each kind

        ~HostFolderController() override;

        // defaultRoot: where copies go when the setting names no place.
        void bind(IdeContext& context, HostsController& hosts, WorkspaceController& workspace, ExplorerController& explorer, QuickPickController& quickPick,
                  std::filesystem::path defaultRoot);
        // The connection was made for this folder, which is about to open.
        bool keepsConnection(const std::string& folder) const;

        bool isOpen() const { return open_ != nullptr; }
        bool connected() const { return open_ != nullptr && connectedTo(*open_); }   // to its host
        std::string title() const;    // "project [Dev box]"; empty: the open folder isn't a host's
        std::string status() const;   // with what waits
        std::string hostName() const { return open_ != nullptr ? open_->name : std::string(); }
        std::shared_ptr<remote::Agent> agent() const;   // its host's; null: not connected
        std::string hostPath() const { return open_ != nullptr ? open_->path : std::string(); }
        newui::Delegate<HostFolderController> onStatusChanged;

        // Before a build or git on the host: compares both sides and sends what waits. The gate opens once the host has everything, or with why it hasn't.
        // compare false: only sends what is known to have changed here.
        void sendAll(bool compare = true);
        const std::shared_ptr<remote::SaveGate>& gate() const { return gate_; }

        // The files changed on both sides, as paths in the folder.
        std::vector<std::string> conflicts() const;
        std::optional<remote::HostCopy::Conflict> conflict(const std::string& relative) const;
        std::filesystem::path local(const std::string& relative) const;
        std::string relativeOf(const std::string& file) const;   // empty: not in the folder
        // The user's answer to one; sum: of the host's version they saw.
        void settle(const std::string& relative, const std::string& sum, bool mine);
        newui::Delegate<HostFolderController, const std::vector<std::string>&> onConflicts;   // new ones
        newui::Delegate<HostFolderController> onSettled;

        // Before the window closes. False: it stays open for now, and closes by itself once everything is sent; or the user wants to stay.
        bool mayClose();
        // After HostsController::shutdown(): nothing on the host is waited for then.
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        struct Settle
        {
            std::string path;
            std::string sum;
            bool mine = true;
        };
        // A host's folder and its copy. The worker has it while working_; only the copy's conflicts are asked for meanwhile.
        struct Project
        {
            std::uint64_t id = 0;
            std::string host;   // remote::Host::shown()
            std::string name;   // and its name in the settings
            std::string path;   // there
            std::unique_ptr<remote::HostCopy> copy;
            bool ready = false;        // its records are open
            std::shared_ptr<remote::Agent> agent;           // the channel's
            std::unique_ptr<remote::HostFolder> channel;
            std::unique_ptr<remote::HostWatch> watch;       // its events are posted to us, with our id
            std::map<std::string, remote::Listed> arrivals; // what it told; only the UI thread has these
            bool large = false;        // the user said yes to its size
        };
        struct Work
        {
            bool sync = false;
            bool look = false;                   // not connected: only finds what waits
            std::vector<Settle> settles;
            std::vector<remote::Listed> arrivals;   // changed on the host
            std::vector<std::string> busy;          // with unsaved edits
            std::map<std::string, bool> paths;   // true: more than its content may have changed
            remote::HostCopy::Allowed allowed;
        };
        struct Done
        {
            remote::HostCopy::Result result;
            std::vector<std::string> waiting;    // of a look
            std::vector<std::string> problems;   // of the settles, and that the host can't be watched
            bool ready = false;
        };

        // The folder picker.
        std::string placeholder() const override;
        void start(QuickPickModel& model) override;
        void picked(const QuickPickItem& item) override;
        void cancelled() override;

        void pickFolder();
        void browse(const std::string& path);
        void openThere(const std::string& path);
        std::filesystem::path root(std::string& error) const;
        std::shared_ptr<Project> newProject(const std::string& host, const std::string& name, const std::string& path, std::filesystem::path place);

        void folderChanged(const std::string& folder);
        void connectionChanged();
        bool connectedTo(const Project& project) const;
        void watch();
        void changed(const newui::FileWatcher::Changes& changes);
        void note(const std::string& relative, bool structure);

        void step();   // starts the next work, when there is some and nothing runs
        void begin(const std::shared_ptr<Project>& project, Work work);
        std::shared_ptr<Project> projectOf(std::uint64_t id) const;   // open or opening; null: neither any more
        std::vector<std::string> busyFiles() const;
        void takePostponed();
        remote::HostWatch::Events watchEvents(std::uint64_t id);
        static Done run(Project& project, const std::shared_ptr<remote::Agent>& agent, const Work& work, const std::atomic<bool>& cancel, const remote::HostCopy::Progress& progress,
                        const remote::HostWatch::Events& events);
        void finished(std::uint64_t id, const Work& work, const Done& done);
        void openingFinished(const Work& work, const Done& done);
        void handle(const Work& work, const Done& done);
        bool askLarge(const Project& project, const remote::HostCopy::Result& result);
        void askDeletes(const std::vector<std::string>& paths);
        void report(const Work& work, const remote::HostCopy::Result& result);
        void openGate();   // when there is nothing more to wait for
        void closeAfterSending();
        bool askToClose();
        std::size_t waitingCount() const;
        void showState();
        void say(const std::string& text);

        IdeContext* context_ = nullptr;
        HostsController* hosts_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        std::filesystem::path defaultRoot_;

        remote::Browsed browsed_;         // what the picker shows
        std::uint64_t browseRun_ = 0;
        std::thread browser_;

        std::uint64_t ids_ = 0;
        std::shared_ptr<Project> opening_;   // its first copy; then it opens
        std::shared_ptr<Project> open_;      // the open folder's
        std::unique_ptr<newui::FileWatcher> watcher_;
        bool sync_ = false;                  // compare everything
        bool stuck_ = false;                 // the last work failed: not again until something changes
        std::string stuckWhy_;
        bool asking_ = false;                // a question about the last work is open
        const std::shared_ptr<remote::SaveGate> gate_ = std::make_shared<remote::SaveGate>();
        std::map<std::string, bool> pending_;
        std::set<std::string> waiting_;      // to be sent, found without a connection
        std::set<std::string> held_;         // deleted here; the user hasn't said whether there too
        std::map<std::string, remote::Listed> postponed_;   // changed on the host, with unsaved edits here
        std::vector<Settle> settles_;
        std::set<std::string> said_;         // notes, once each
        std::vector<std::string> answered_;  // deleted here, and the user has said: to be done as `deletes_` says
        remote::HostCopy::Allowed::Deletes deletes_ = remote::HostCopy::Allowed::Deletes::Ask;

        bool working_ = false;
        std::size_t sending_ = 0;            // files in it
        std::atomic<bool> cancel_{false};
        std::thread worker_;
        bool closing_ = false;               // as soon as all is sent
        bool leaving_ = false;               // the user said to close anyway
    };
}
