#include "HostFolderController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../OutputController.h"
#include "../WorkspaceController.h"
#include "HostsController.h"

#include <DocumentTabs.h>
#include <Settings.h>

#include <paths/paths.h>
#include <remote/work.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <algorithm>
#include <utility>

namespace codetools
{
    namespace fs = std::filesystem;
    using CodeToolsVsix::Settings;
    using remote::HostCopy;

    namespace
    {
        // The picker's items; a folder's is kInto and its name.
        constexpr const char* kOpen = "open";
        constexpr const char* kUp = "up";
        constexpr const char* kOtherPath = "path";
        constexpr const char* kOtherHost = "host";
        constexpr const char* kInto = "in/";

        std::string counted(std::size_t count, const std::string& what)
        {
            return std::to_string(count) + " " + what + (count == 1 ? "" : "s");
        }

        std::string nameOf(const std::string& path)
        {
            return path.substr(path.rfind('/') + 1);
        }

        std::string parentOf(const std::string& path)
        {
            const std::size_t slash = path.rfind('/');
            return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
        }

        bool samePlace(const fs::path& a, const fs::path& b)
        {
            return paths::isUnder(a.wstring(), b.wstring()) && paths::isUnder(b.wstring(), a.wstring());
        }
    }

    HostFolderController::~HostFolderController() = default;

    void HostFolderController::bind(IdeContext& context, HostsController& hosts, WorkspaceController& workspace, ExplorerController& explorer, QuickPickController& quickPick,
                                    fs::path defaultRoot)
    {
        context_ = &context;
        hosts_ = &hosts;
        workspace_ = &workspace;
        explorer_ = &explorer;
        quickPick_ = &quickPick;
        defaultRoot_ = std::move(defaultRoot);
        context.commands->add(hostCommand({ "remote.openFolder", [this]() { pickFolder(); }, [this]() { return opening_ == nullptr; } }));
        connect(hosts.onFolderWanted, [this](HostsController&) {
            browse({});
            return newui::SyncReturn::Handled;
        });
        connect(hosts.onConnectionChanged, [this](HostsController&) {
            connectionChanged();
            return newui::SyncReturn::Ignored;
        });
        connect(explorer.onFolderChanged, [this](ExplorerController&, const std::string& folder) {
            folderChanged(folder);
            return newui::SyncReturn::Ignored;
        });
        connect(context.documents->tabs().onStateChanged, [this](CodeToolsVsix::DocumentTabs&) {
            if (!postponed_.empty() && !working_)
            {
                step();   // one may have no unsaved edits any more
            }
            return newui::SyncReturn::Ignored;
        });
        connect(context.documents->onSaved, [this](DocumentsController&, const std::string& file) {
            // The watcher would tell too, a little later.
            const std::string relative = relativeOf(file);
            if (!relative.empty())
            {
                note(relative, false);
                step();
            }
            return newui::SyncReturn::Ignored;
        });
    }

    void HostFolderController::shutdown()
    {
        cancel_ = true;
        closing_ = false;
        gate_->end("codetools is closing");
        watcher_.reset();
        for (std::thread* thread : { &worker_, &browser_ })
        {
            if (thread->joinable())
            {
                thread->join();
            }
        }
        for (const std::shared_ptr<Project>& project : { open_, opening_ })
        {
            if (project != nullptr)
            {
                project->watch.reset();   // it posts to us
            }
        }
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void HostFolderController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    // ---- picking one ----

    void HostFolderController::pickFolder()
    {
        if (hosts_->agent() != nullptr)
        {
            browse({});
            return;
        }
        hosts_->pickForFolder();   // onFolderWanted, once connected
    }

    void HostFolderController::browse(const std::string& path)
    {
        const std::shared_ptr<remote::Agent> agent = hosts_->agent();
        if (agent == nullptr)
        {
            return;
        }
        if (browser_.joinable())
        {
            browser_.join();   // it ends with an answer, or with the connection
        }
        browser_ = std::thread([this, agent, path, run = ++browseRun_, loop = &newui::RunLoop::current()]() {
            remote::Browsed found = remote::browse(*agent, path);
            loop->post(this, [this, agent, run, found = std::move(found)]() {
                if (run != browseRun_ || agent != hosts_->agent())
                {
                    return;
                }
                if (!found.error.empty())
                {
                    say("Can't list the folder on " + hosts_->host().name + ": " + found.error);
                    if (browsed_.path.empty())
                    {
                        cancelled();
                        return;
                    }
                }
                else
                {
                    browsed_ = found;
                }
                quickPick_->open(*this);
            });
        });
    }

    std::string HostFolderController::placeholder() const
    {
        return "Open a folder on " + hosts_->host().name;
    }

    void HostFolderController::start(QuickPickModel& model)
    {
        std::vector<QuickPickItem> items;
        const auto add = [&items](const std::string& text, const std::string& detail, const std::string& id) {
            QuickPickItem item;
            item.text = text;
            item.detail = detail;
            item.id = id;
            items.push_back(std::move(item));
        };
        if (browsed_.refusal.empty())
        {
            add("Open " + nameOf(browsed_.path), browsed_.path, kOpen);
        }
        if (browsed_.path != "/")
        {
            add("..", parentOf(browsed_.path), kUp);
        }
        for (const std::string& folder : browsed_.folders)
        {
            if (newui::wideToUtf8(newui::utf8ToWide(folder)) == folder)   // else it can't be shown, nor kept
            {
                add(folder, {}, kInto + folder);
            }
        }
        add("Another Path...", "type it", kOtherPath);
        add("Another Host...", {}, kOtherHost);
        model.add(std::move(items));
        model.setNote(browsed_.path + (browsed_.more ? "  (not all folders are shown)" : "") + (browsed_.refusal.empty() ? "" : "  (" + browsed_.refusal + ")"));
    }

    void HostFolderController::picked(const QuickPickItem& item)
    {
        // Once the popup is gone: a dialog or the next popup may follow.
        newui::RunLoop::current().post(this, [this, id = item.id]() {
            if (id == kOpen)
            {
                openThere(browsed_.path);
            }
            else if (id == kUp)
            {
                browse(parentOf(browsed_.path));
            }
            else if (id == kOtherHost)
            {
                hosts_->pickForFolder();
            }
            else if (id == kOtherPath)
            {
                std::u16string text;
                if (newui::TextInputDialog::ask(context_->frame, "Open Folder on Host", "Its full path on the host:", text))
                {
                    browse(newui::utf16ToUtf8(text));
                }
                else
                {
                    cancelled();
                }
            }
            else if (id.rfind(kInto, 0) == 0)
            {
                browse((browsed_.path == "/" ? "" : browsed_.path) + "/" + id.substr(std::string(kInto).size()));
            }
        });
    }

    void HostFolderController::cancelled()
    {
        hosts_->folderPicked(false);
    }

    fs::path HostFolderController::root(std::string& error) const
    {
        const std::wstring set = Settings::instance().getString(Settings::kRemoteCopies);
        if (set.empty())
        {
            return defaultRoot_;
        }
        const std::optional<paths::LocalPath> local = paths::LocalPath::from(paths::CheckedPath::check(set));
        if (!local)
        {
            error = "Options, Remote Hosts, Copies of host folders names no folder on this computer's own drives";
            return {};
        }
        return local->str();
    }

    std::shared_ptr<HostFolderController::Project> HostFolderController::newProject(const std::string& host, const std::string& name, const std::string& path, fs::path place)
    {
        auto project = std::make_shared<Project>();
        project->id = ++ids_;
        project->host = host;
        project->name = name;
        project->path = path;
        project->copy = std::make_unique<HostCopy>(std::move(place), host, path);
        return project;
    }

    void HostFolderController::openThere(const std::string& path)
    {
        std::string error;
        const fs::path folder = root(error);
        if (!error.empty())
        {
            say("Not opened: " + error);
            cancelled();
            return;
        }
        const std::string host = hosts_->host().shown();
        const std::string name = hosts_->host().name;
        const fs::path place = HostCopy::placeFor(folder, host, path);
        if (open_ != nullptr && samePlace(open_->copy->folder(), place))
        {
            hosts_->folderPicked(true);
            sync_ = true;
            step();
            return;
        }
        const HostFolderState known = workspace_->hostFolderOf(place);
        if (known.host != host || known.path != path)
        {
            const std::shared_ptr<remote::Agent> agent = hosts_->agent();
            const std::string question = "Open " + path + " on " + name + " (" + host + ")?\n\ncodetools works on a copy of its files in\n" + place.u8string() +
                                         "\n\nand saves into the folder on the host: what you or a tool change, add, rename or delete in the copy is changed there too. A file that was "
                                         "changed there meanwhile is never overwritten without asking.";
            const bool yes = newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Open Folder on Host", newui::MessageBoxButtons::YesNo,
                                                           newui::MessageBoxIcon::Question) == newui::DialogResult::Yes;
            if (!yes || agent != hosts_->agent())
            {
                cancelled();
                return;
            }
        }
        opening_ = newProject(host, name, path, place);
        opening_->large = known.large && known.host == host && known.path == path;
        say("Copying " + path + " from " + name + "...");
        context_->commands->invalidate();
        step();
    }

    // ---- the open folder ----

    bool HostFolderController::keepsConnection(const std::string& folder) const
    {
        return opening_ != nullptr && samePlace(opening_->copy->folder(), fs::u8path(folder));
    }

    void HostFolderController::folderChanged(const std::string& folder)
    {
        const fs::path place = fs::u8path(folder);
        if (open_ != nullptr && samePlace(open_->copy->folder(), place))
        {
            connectionChanged();
            return;
        }
        if (open_ != nullptr)
        {
            const std::size_t count = waitingCount();
            if (count > 0)
            {
                OutputController::append(counted(count, "change") + " in " + title() + (count == 1 ? " isn't" : " aren't") + " on the host yet. " + (count == 1 ? "It is" : "They are") +
                                         " sent the next time you open it and connect.");
            }
            cancel_ = cancel_ || opening_ == nullptr;   // what runs is the old folder's
        }
        watcher_.reset();
        open_.reset();
        pending_.clear();
        waiting_.clear();
        held_.clear();
        postponed_.clear();
        settles_.clear();
        said_.clear();
        answered_.clear();
        sync_ = stuck_ = closing_ = false;
        if (opening_ != nullptr && samePlace(opening_->copy->folder(), place))
        {
            open_ = std::move(opening_);
            opening_.reset();
            workspace_->setHostFolder({ open_->host, open_->path, open_->large });
            workspace_->allowHost(open_->host);
            hosts_->folderPicked(true);
        }
        else
        {
            const HostFolderState state = workspace_->hostFolder();
            if (!state.host.empty() && state.path.size() > 1 && state.path.front() == '/')
            {
                open_ = newProject(state.host, hosts_->nameOf(state.host), state.path, place);
                open_->large = state.large;
                pending_[std::string()] = true;
                say(title() + " is a copy of " + state.path + " on " + open_->name + ". Tools > Connect to Host... sends your changes and gets those made there.");
            }
        }
        watch();
        showState();
        step();
        openGate();
    }

    void HostFolderController::watch()
    {
        if (open_ == nullptr)
        {
            return;
        }
        newui::FileWatcher::Options options;
        options.debounce = kDebounce;
        options.ignore = [](const std::string& path) {
            const std::string name = newui::toLowerCase(newui::normalizePath(path)) + "/";
            return name.find("/.git/") != std::string::npos || name.find("/.codetools/") != std::string::npos;
        };
        watcher_ = std::make_unique<newui::FileWatcher>(newui::RunLoop::current());
        if (watcher_->watch(newui::normalizePath(open_->copy->folder().u8string()), options) == newui::FileWatcher::kInvalidWatch)
        {
            say("The copy can't be watched: only what you save in the editors is sent to " + open_->name);
        }
        connect(watcher_->onChanged, [this](newui::FileWatcher&, const newui::FileWatcher::Changes& changes) {
            changed(changes);
            return newui::SyncReturn::Handled;
        });
    }

    void HostFolderController::changed(const newui::FileWatcher::Changes& changes)
    {
        for (const newui::FileWatcher::Change& change : changes)
        {
            if (change.action == newui::FileWatcher::Action::Overflow)
            {
                sync_ = true;
                pending_[std::string()] = true;
                continue;
            }
            const bool structure = change.action != newui::FileWatcher::Action::Modified;
            for (const std::string* path : { &change.path, &change.oldPath })
            {
                const std::string relative = path->empty() ? std::string() : relativeOf(*path);
                if (!relative.empty())
                {
                    note(relative, structure);
                }
            }
        }
        step();
    }

    void HostFolderController::note(const std::string& relative, bool structure)
    {
        bool& all = pending_[relative];
        all = all || structure;
        stuck_ = false;
    }

    std::string HostFolderController::relativeOf(const std::string& file) const
    {
        if (open_ == nullptr)
        {
            return std::string();
        }
        const std::wstring path = fs::u8path(file).lexically_normal().make_preferred().wstring();
        const std::wstring folder = open_->copy->folder().lexically_normal().make_preferred().wstring();
        if (path.size() <= folder.size() + 1 || !paths::isUnder(path, folder))
        {
            return std::string();
        }
        return fs::path(path.substr(folder.size() + 1)).generic_u8string();   // not lexically_relative(): "d:" and "D:"
    }

    fs::path HostFolderController::local(const std::string& relative) const
    {
        return open_ != nullptr ? (open_->copy->folder() / fs::u8path(relative)).make_preferred() : fs::path();
    }

    bool HostFolderController::connectedTo(const Project& project) const
    {
        return hosts_->agent() != nullptr && hosts_->host().shown() == project.host;
    }

    std::shared_ptr<remote::Agent> HostFolderController::agent() const
    {
        return connected() ? hosts_->agent() : nullptr;
    }

    void HostFolderController::connectionChanged()
    {
        ++browseRun_;
        if (opening_ != nullptr && !working_ && !connectedTo(*opening_))
        {
            opening_.reset();
        }
        if (open_ != nullptr && connectedTo(*open_))
        {
            sync_ = true;
            open_->name = hosts_->host().name;
        }
        stuck_ = false;
        showState();
        step();
        openGate();
    }

    // ---- the work ----

    void HostFolderController::step()
    {
        if (working_)
        {
            return;
        }
        if (opening_ != nullptr)
        {
            if (connectedTo(*opening_))
            {
                opening_->arrivals.clear();   // all is compared
                Work work;
                work.sync = true;
                work.allowed.large = opening_->large;
                begin(opening_, std::move(work));
            }
            return;
        }
        if (open_ == nullptr || stuck_)
        {
            return;
        }
        Work work;
        if (!connectedTo(*open_))
        {
            if (!pending_.empty())
            {
                work.look = true;
                work.paths = std::move(pending_);
                pending_.clear();
                begin(open_, std::move(work));
            }
            return;
        }
        work.allowed.large = open_->large;
        if (!answered_.empty())
        {
            // By themselves: the answer was about these files only.
            work.allowed.deletes = deletes_;
            for (const std::string& path : answered_)
            {
                work.paths[path] = true;
            }
            answered_.clear();
            begin(open_, std::move(work));
            return;
        }
        for (const std::string& path : waiting_)
        {
            pending_.emplace(path, true);
        }
        waiting_.clear();
        takePostponed();
        if (!sync_ && settles_.empty() && pending_.empty() && open_->arrivals.empty())
        {
            return;
        }
        work.sync = sync_ || pending_.count(std::string()) != 0;
        sync_ = false;
        if (work.sync)
        {
            postponed_.clear();   // found again
        }
        else
        {
            for (const auto& [path, file] : open_->arrivals)
            {
                work.arrivals.push_back(file);
            }
        }
        open_->arrivals.clear();
        work.settles = std::move(settles_);
        settles_.clear();
        work.paths = std::move(pending_);
        pending_.clear();
        begin(open_, std::move(work));
    }

    std::shared_ptr<HostFolderController::Project> HostFolderController::projectOf(std::uint64_t id) const
    {
        return open_ != nullptr && open_->id == id ? open_ : opening_ != nullptr && opening_->id == id ? opening_ : nullptr;
    }

    std::vector<std::string> HostFolderController::busyFiles() const
    {
        std::vector<std::string> files;
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            const CodeToolsVsix::NativeEditor* editor = tabs.editorAt(i);
            const std::string relative = editor != nullptr && editor->isDirty() ? relativeOf(newui::wideToUtf8(tabs.pathAt(i))) : std::string();
            if (!relative.empty())
            {
                files.push_back(relative);
            }
        }
        return files;
    }

    void HostFolderController::takePostponed()
    {
        if (postponed_.empty())
        {
            return;
        }
        std::set<std::string> busy;
        for (const std::string& path : busyFiles())
        {
            busy.insert(newui::toLowerCase(path));
        }
        for (auto it = postponed_.begin(); it != postponed_.end();)
        {
            const bool still = busy.count(newui::toLowerCase(it->first)) != 0;
            if (!still)
            {
                open_->arrivals.emplace(it->first, it->second);   // a newer one stays
            }
            it = still ? std::next(it) : postponed_.erase(it);
        }
    }

    remote::HostWatch::Events HostFolderController::watchEvents(std::uint64_t id)
    {
        remote::HostWatch::Events events;
        newui::RunLoop* loop = &newui::RunLoop::current();
        events.changed = [this, id, loop](std::vector<remote::Listed> files) {
            loop->post(this, [this, id, files = std::move(files)]() {
                if (const std::shared_ptr<Project> project = projectOf(id))
                {
                    for (const remote::Listed& file : files)
                    {
                        project->arrivals[file.path] = file;
                    }
                    stuck_ = false;
                    step();
                }
            });
        };
        events.polling = [this, id, loop](const std::string& reason) {
            loop->post(this, [this, id, reason]() {
                if (const std::shared_ptr<Project> project = projectOf(id))
                {
                    OutputController::append(project->path + " on " + project->name + " is looked through every few seconds for changes: " + reason);
                }
            });
        };
        events.ended = [this, id, loop](const std::string& error) {
            loop->post(this, [this, id, error]() {
                const std::shared_ptr<Project> project = projectOf(id);
                if (project != nullptr && connectedTo(*project))
                {
                    say("Changes on " + project->name + " aren't seen any more until you connect again: " + error);
                }
            });
        };
        return events;
    }

    void HostFolderController::begin(const std::shared_ptr<Project>& project, Work work)
    {
        work.busy = project == open_ ? busyFiles() : std::vector<std::string>();
        if (worker_.joinable())
        {
            worker_.join();   // it has ended: working_ is false
        }
        cancel_ = false;
        working_ = true;
        sending_ = work.look ? 0 : work.paths.size() - work.paths.count(std::string());
        newui::RunLoop* loop = &newui::RunLoop::current();
        const HostCopy::Progress progress = [this, loop, name = project->name, last = std::chrono::steady_clock::now()](std::size_t done, std::size_t all) mutable {
            const auto now = std::chrono::steady_clock::now();
            if (now - last >= kProgressEvery)
            {
                last = now;
                loop->post(this, [this, name, done, all]() { context_->status("Copying from " + name + ": " + std::to_string(done) + " of " + std::to_string(all)); });
            }
        };
        worker_ = std::thread([this, loop, progress, events = watchEvents(project->id), project = project, work = std::move(work), agent = work.look ? nullptr : hosts_->agent()]() mutable {
            Done done = run(*project, agent, work, cancel_, progress, events);
            const std::uint64_t id = project->id;
            project.reset();   // the last one, when the folder was closed meanwhile: its records are free then
            loop->post(this, [this, id, work = std::move(work), done = std::move(done)]() {
                working_ = false;
                sending_ = 0;
                finished(id, work, done);
                context_->commands->invalidate();
            });
        });
    }

    HostFolderController::Done HostFolderController::run(Project& project, const std::shared_ptr<remote::Agent>& agent, const Work& work, const std::atomic<bool>& cancel,
                                                         const HostCopy::Progress& progress, const remote::HostWatch::Events& events)
    {
        Done done;
        done.ready = project.ready || project.copy->open(done.result.error);
        project.ready = done.ready;
        if (!done.ready)
        {
            return done;
        }
        std::vector<std::string> paths;
        for (const auto& [path, structure] : work.paths)
        {
            // A folder is said to be modified whenever something in it is.
            std::error_code ec;
            if (!path.empty() && (structure || !fs::is_directory(project.copy->folder() / fs::u8path(path), ec)))
            {
                paths.push_back(path);
            }
        }
        if (work.look)
        {
            done.waiting = work.paths.count(std::string()) != 0 ? project.copy->changed() : project.copy->changed(paths);
            return done;
        }
        if (project.agent != agent || project.channel == nullptr || project.channel->ended())
        {
            project.channel.reset();
            project.watch.reset();   // before its agent
            project.agent = agent;
            project.channel = std::make_unique<remote::HostFolder>(*agent);
            std::string real;
            if (!project.channel->open(project.path, done.result.error, real))
            {
                project.channel.reset();
                return done;
            }
            // Before anything is listed: what changes after that is told.
            project.watch = std::make_unique<remote::HostWatch>(*agent);
            std::string error;
            if (!project.watch->start(project.path, events, error))
            {
                done.problems.push_back("Changes on " + project.name + " are only seen when you connect: " + error);
            }
        }
        project.copy->setBusy(work.busy);
        for (const Settle& settle : work.settles)
        {
            std::string problem;
            if (settle.mine)
            {
                project.copy->keepMine(settle.path, settle.sum);   // false: another version came, which is asked about
                paths.push_back(settle.path);
            }
            else if (!project.copy->takeTheirs(settle.path, problem))
            {
                done.problems.push_back(problem);
            }
        }
        if (work.sync)
        {
            done.result = project.copy->sync(*project.channel, work.allowed, cancel, progress);
            return done;
        }
        HostCopy::Result came;
        if (!work.arrivals.empty())
        {
            came = project.copy->receive(*project.channel, work.arrivals, work.allowed, cancel);
            if (!came.error.empty() || came.askFiles != 0)
            {
                done.result = std::move(came);
                return done;
            }
        }
        done.result = project.copy->send(*project.channel, paths, work.allowed, cancel);
        const auto join = [](std::vector<std::string>& to, const std::vector<std::string>& from) { to.insert(to.begin(), from.begin(), from.end()); };
        join(done.result.notes, came.notes);
        join(done.result.fetched, came.fetched);
        join(done.result.removed, came.removed);
        join(done.result.sent, came.sent);
        join(done.result.conflicts, came.conflicts);
        done.result.postponed = std::move(came.postponed);
        return done;
    }

    void HostFolderController::finished(std::uint64_t id, const Work& work, const Done& done)
    {
        if (opening_ != nullptr && opening_->id == id)
        {
            openingFinished(work, done);
        }
        else if (open_ != nullptr && open_->id == id)
        {
            handle(work, done);
        }
        showState();
        openGate();
        step();
        closeAfterSending();
    }

    void HostFolderController::sendAll(bool compare)
    {
        gate_->begin();
        sync_ = sync_ || compare;
        stuck_ = false;
        step();
        openGate();
    }

    void HostFolderController::openGate()
    {
        if (!gate_->waiting() || asking_)
        {
            return;
        }
        if (!connected())
        {
            gate_->end("not connected to the folder's host");
        }
        else if (stuck_)
        {
            gate_->end("not everything is on " + open_->name + ": " + stuckWhy_);
        }
        else if (!working_ && !sync_ && pending_.empty() && settles_.empty() && answered_.empty())
        {
            const std::vector<std::string> both = conflicts();
            gate_->end(both.empty() ? "" : both.front() + (both.size() == 1 ? " was" : " and " + std::to_string(both.size() - 1) + " more were") + " changed here and on " +
                                               open_->name + ". Merge first, then try again");
        }
    }

    void HostFolderController::openingFinished(const Work& work, const Done& done)
    {
        const std::string what = opening_->path + " on " + opening_->name;
        if (!done.result.error.empty())
        {
            say("Not opened: " + what + ": " + done.result.error);
            opening_.reset();
            hosts_->folderPicked(false);
            return;
        }
        if (done.result.askFiles != 0)
        {
            const std::uint64_t id = opening_->id;
            const bool yes = askLarge(*opening_, done.result);
            if (opening_ == nullptr || opening_->id != id)
            {
                return;   // the connection ended while the question was open
            }
            if (!yes)
            {
                say("Not opened: " + what);
                opening_.reset();
                hosts_->folderPicked(false);
                return;
            }
            opening_->large = true;
            return;   // step() goes on
        }
        const fs::path place = opening_->copy->folder();
        explorer_->openFolder(place.u8string());   // folderChanged() takes it over
        if (opening_ != nullptr)
        {
            say("Not opened: " + what);
            opening_.reset();
            hosts_->folderPicked(false);
            return;
        }
        handle(work, done);
    }

    void HostFolderController::handle(const Work& work, const Done& done)
    {
        const HostCopy::Result& result = done.result;
        for (const std::string& problem : done.problems)
        {
            say(problem);
        }
        if (work.look && done.ready)
        {
            waiting_.insert(done.waiting.begin(), done.waiting.end());
            return;
        }
        report(work, result);
        if (!result.error.empty() || !done.ready)
        {
            // All of it again, when there is a connection or something changes.
            for (const auto& [path, structure] : work.paths)
            {
                note(path, structure);
            }
            settles_.insert(settles_.begin(), work.settles.begin(), work.settles.end());
            sync_ = sync_ || work.sync || !work.arrivals.empty();
            stuck_ = !done.ready || connectedTo(*open_);
            if (stuck_)
            {
                stuckWhy_ = result.error;
                say(title() + ": " + result.error);
            }
            return;
        }
        const std::uint64_t id = open_->id;
        if (result.askFiles != 0)
        {
            asking_ = true;
            const bool yes = askLarge(*open_, result);
            asking_ = false;
            if (open_ != nullptr && open_->id == id)
            {
                for (const auto& [path, structure] : work.paths)
                {
                    note(path, structure);
                }
                open_->large = yes;
                sync_ = true;
                stuck_ = !yes;
                stuckWhy_ = "the files there weren't to be copied";
                if (yes)
                {
                    workspace_->setHostFolder({ open_->host, open_->path, true });
                }
            }
            return;
        }
        for (const std::vector<std::string>* paths : { &result.deleted, &result.fetched })
        {
            for (const std::string& path : *paths)
            {
                held_.erase(path);
            }
        }
        for (const std::string& path : result.conflicts)
        {
            postponed_.erase(path);
        }
        for (const remote::Listed& file : result.postponed)
        {
            postponed_[file.path] = file;
            say(file.path + " was changed on " + open_->name + " too. Save yours to merge them, or close it without saving to get the host's.");
        }
        if (!result.askDeletes.empty())
        {
            asking_ = true;
            askDeletes(result.askDeletes);
            asking_ = false;
        }
        if (open_ == nullptr || open_->id != id)
        {
            return;
        }
        if (!result.conflicts.empty())
        {
            closing_ = false;
            onConflicts(*this, result.conflicts);
        }
        else if (!work.settles.empty())
        {
            onSettled(*this);
        }
    }

    bool HostFolderController::askLarge(const Project& project, const HostCopy::Result& result)
    {
        const std::string question = project.path + " on " + project.name + " has " + counted(result.askFiles, "file") + ", and " + std::to_string((result.askBytes >> 20) + 1) +
                                     " MB of them are to be copied here.\n\nCopy them?";
        return newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Open Folder on Host", newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Question) ==
               newui::DialogResult::Yes;
    }

    void HostFolderController::askDeletes(const std::vector<std::string>& paths)
    {
        closing_ = false;
        const std::uint64_t id = open_->id;
        std::string question = counted(paths.size(), "file") + (paths.size() == 1 ? " was" : " were") + " deleted here:\n\n";
        for (std::size_t i = 0; i < paths.size() && i < 5; ++i)
        {
            question += "    " + paths[i] + "\n";
        }
        question += std::string(paths.size() > 5 ? "    ...\n" : "") + "\nYes: delete them on " + open_->name + " too\nNo: get them back from there\nCancel: decide later";
        const newui::DialogResult answer =
            newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Files Deleted Here", newui::MessageBoxButtons::YesNoCancel, newui::MessageBoxIcon::Warning);
        if (open_ == nullptr || open_->id != id)
        {
            return;
        }
        if (answer != newui::DialogResult::Yes && answer != newui::DialogResult::No)
        {
            held_.insert(paths.begin(), paths.end());
            return;
        }
        deletes_ = answer == newui::DialogResult::Yes ? HostCopy::Allowed::Deletes::Yes : HostCopy::Allowed::Deletes::Restore;
        answered_ = paths;
        for (const std::string& path : paths)
        {
            held_.erase(path);
        }
    }

    void HostFolderController::report(const Work& work, const HostCopy::Result& result)
    {
        const std::string& host = open_->name;
        const auto list = [](const std::string& what, const std::vector<std::string>& paths) {
            for (std::size_t i = 0; i < paths.size() && i < kMaxNamed; ++i)
            {
                OutputController::append("    " + what + paths[i]);
            }
            if (paths.size() > kMaxNamed)
            {
                OutputController::append("    " + what + "and " + std::to_string(paths.size() - kMaxNamed) + " more");
            }
        };
        const bool nothing = result.fetched.empty() && result.sent.empty() && result.deleted.empty() && result.removed.empty() && result.conflicts.empty();
        if (work.sync && result.error.empty() && result.askFiles == 0 && !(nothing && gate_->waiting()))   // a build says what it does itself
        {
            say(title() + ": " + counted(result.fetched.size(), "file") + " copied from " + host + ", " + std::to_string(result.sent.size()) + " sent there" +
                (result.conflicts.empty() ? "" : ", " + std::to_string(result.conflicts.size()) + " changed on both sides") + (result.notes.empty() ? "" : ". Output says what was left out"));
        }
        else if (result.sent.size() == 1)
        {
            context_->status("Saved on " + host + ": " + result.sent.front());
        }
        else if (!result.sent.empty())
        {
            context_->status("Saved on " + host + ": " + counted(result.sent.size(), "file"));
        }
        else if (result.fetched.size() + result.removed.size() == 1)
        {
            context_->status("Changed on " + host + ": " + (result.fetched.empty() ? result.removed : result.fetched).front());
        }
        else if (!result.fetched.empty() || !result.removed.empty())
        {
            context_->status("Changed on " + host + ": " + counted(result.fetched.size() + result.removed.size(), "file"));
        }
        else if (!result.deleted.empty())
        {
            context_->status("Deleted on " + host + ": " + counted(result.deleted.size(), "file"));
        }
        list("deleted on " + host + ": ", result.deleted);
        list("deleted here, as it is gone on " + host + ": ", result.removed);
        list("changed on both sides: ", result.conflicts);
        for (const std::string& text : result.notes)
        {
            if (said_.insert(text).second)
            {
                OutputController::append("    " + text);
            }
        }
    }

    // ---- conflicts ----

    std::vector<std::string> HostFolderController::conflicts() const
    {
        return open_ != nullptr ? open_->copy->conflicts() : std::vector<std::string>();
    }

    std::optional<HostCopy::Conflict> HostFolderController::conflict(const std::string& relative) const
    {
        return open_ != nullptr ? open_->copy->conflict(relative) : std::nullopt;
    }

    void HostFolderController::settle(const std::string& relative, const std::string& sum, bool mine)
    {
        settles_.push_back({ relative, sum, mine });
        stuck_ = false;
        step();
    }

    // ---- closing ----

    std::size_t HostFolderController::waitingCount() const
    {
        const std::size_t unsent = pending_.size() - pending_.count(std::string());
        return open_ != nullptr ? unsent + sending_ + waiting_.size() + held_.size() + answered_.size() + conflicts().size() : 0;
    }

    bool HostFolderController::askToClose()
    {
        const std::size_t count = waitingCount();
        const std::string question = counted(count, "change") + " in " + title() + (count == 1 ? " isn't" : " aren't") + " on the host yet.\n\n" + (count == 1 ? "It stays" : "They stay") +
                                     " in the copy here, and " + (count == 1 ? "is" : "are") + " sent the next time you open the folder and connect. Close anyway?";
        return newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Changes Not Sent", newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Warning) ==
               newui::DialogResult::Yes;
    }

    bool HostFolderController::mayClose()
    {
        if (leaving_ || waitingCount() == 0)
        {
            return true;
        }
        if (closing_)
        {
            return false;   // soon
        }
        if (!connectedTo(*open_) || stuck_ || (pending_.empty() && sending_ == 0))
        {
            return askToClose();
        }
        closing_ = true;
        say("Sending your changes to " + open_->name + ", then codetools closes...");
        newui::RunLoop::current().postDelayed(this, kCloseWait, [this]() {
            if (closing_)
            {
                closing_ = false;
                leaving_ = waitingCount() == 0 || askToClose();
                if (leaving_)
                {
                    context_->commands->run("file.exit");
                }
            }
            return true;   // once
        });
        step();
        return false;
    }

    void HostFolderController::closeAfterSending()
    {
        if (!closing_ || working_)
        {
            return;
        }
        closing_ = false;
        if (waitingCount() == 0)
        {
            context_->commands->run("file.exit");
        }
        else
        {
            say("Not closed: not everything could be sent.");
        }
    }

    // ---- what is shown ----

    std::string HostFolderController::title() const
    {
        return open_ != nullptr ? nameOf(open_->path) + " [" + open_->name + "]" : std::string();
    }

    std::string HostFolderController::status() const
    {
        if (open_ == nullptr)
        {
            return std::string();
        }
        std::string text = title();
        const std::size_t both = conflicts().size();
        const std::size_t waiting = waitingCount() - both;
        if (!connectedTo(*open_))
        {
            text += " - not connected";
        }
        if (waiting > 0)
        {
            text += " - " + counted(waiting, "change") + " to send";
        }
        if (both > 0)
        {
            text += " - " + std::to_string(both) + " changed on both sides";
        }
        return text;
    }

    void HostFolderController::showState()
    {
        std::map<std::wstring, std::string> notes;
        if (open_ != nullptr)
        {
            for (const std::string& path : waiting_)
            {
                notes[local(path).wstring()] = "not sent yet";
            }
            for (const auto& [path, file] : postponed_)
            {
                notes[local(path).wstring()] = "changed on " + open_->name + " too";
            }
            for (const std::string& path : conflicts())
            {
                notes[local(path).wstring()] = "changed on " + open_->name + " too";
            }
        }
        context_->documents->tabs().setTitleNotes(notes);
        context_->commands->invalidate();
        onStatusChanged(*this);
    }

    void HostFolderController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append(text);
    }
}
