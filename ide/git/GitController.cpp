#include "GitController.h"

#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../ExplorerController.h"
#include "../OutputController.h"
#include "../WorkspaceController.h"
#include "../remote/HostFolderController.h"
#include "GitActOptions.h"
#include "GitModel.h"

#include <ExplorerModel.h>
#include <ProjectExplorer.h>

#include <git/changes.h>
#include <paths/paths.h>
#include <remote/git.h>

#include <newui/controls.h>
#include <newui/filewatcher.h>
#include <newui/frame.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <newui/win32/nativehandles.h>

#include <fstream>
#include <iterator>
#include <stdexcept>

namespace codetools
{
    namespace fs = std::filesystem;
    using CodeToolsVsix::ExplorerFileStates;
    using CodeToolsVsix::ProjectExplorer;

    namespace
    {
        std::vector<std::string> linesOf(const std::string& text)
        {
            std::vector<std::string> lines;
            for (std::size_t from = 0; from < text.size();)
            {
                std::size_t end = text.find('\n', from);
                end = end == std::string::npos ? text.size() : end;
                std::string line = text.substr(from, end - from);
                // Progress is written over itself: the last of it.
                const std::size_t over = line.find_last_not_of('\r');
                line.resize(over == std::string::npos ? 0 : over + 1);
                const std::size_t start = line.rfind('\r');
                lines.push_back(start == std::string::npos ? line : line.substr(start + 1));
                from = end + 1;
            }
            return lines;
        }

        // As it would be typed, for Output.
        std::string shownCommand(const std::vector<std::string>& args)
        {
            std::string out = "git";
            for (const std::string& arg : args)
            {
                const bool plain = !arg.empty() && arg.find_first_of(" \t\"\n") == std::string::npos;
                out += " " + (plain ? arg : "\"" + arg + "\"");
            }
            return out;
        }

        std::shared_ptr<const ExplorerFileStates> statesOf(const git::Status& status, const fs::path& root)
        {
            auto states = std::make_shared<ExplorerFileStates>();
            const std::string top = ExplorerFileStates::keyOf(root.u8string());
            for (const git::StatusEntry& entry : status.entries)
            {
                std::string key = ExplorerFileStates::keyOf(top + "/" + entry.path);
                if (entry.ignored)
                {
                    states->ignored.insert(std::move(key));
                    continue;
                }
                const git::FileState state = entry.state();
                const bool conflict = state == git::FileState::Conflicted;
                const std::string part = !entry.isStaged() ? "" : entry.isUnstaged() ? "-partly" : "-staged";
                states->states[key] = { conflict ? "conflict" : git::stateName(state) + part, git::stateName(state) };
                // The folders it is in: until one that says as much already.
                for (std::size_t slash = key.rfind('/'); slash != std::string::npos && slash > top.size(); slash = key.rfind('/'))
                {
                    key.resize(slash);
                    const auto [folder, added] = states->states.insert({ key, { "folder", "changes inside" } });
                    if (!added && (!conflict || folder->second.icon == "conflict"))
                    {
                        break;
                    }
                    if (conflict)
                    {
                        folder->second = { "conflict", "conflict inside" };
                    }
                }
            }
            return states;
        }
    }

    GitController::GitController() = default;
    GitController::~GitController() = default;

    void GitController::bind(IdeContext& context, ExplorerController& explorer, WorkspaceController& workspace, HostFolderController& hostFolder)
    {
        context_ = &context;
        explorer_ = &explorer;
        workspace_ = &workspace;
        hostFolder_ = &hostFolder;
        loop_ = &newui::RunLoop::current();
        model_ = createOwned<GitModel>();
        askpass_ = createOwned<Askpass>();
        askpass_->bind(context, "git");
        pane_ = context.frame->rootView().findView<newui::StatusPane>("statusBranch");
        if (pane_ == nullptr)
        {
            throw std::runtime_error("GitController::bind: codetools.newui has no statusBranch");
        }
        connect(pane_->onMouseUp, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            loop_->post(this, [this]() { onBranchClicked(*this); });
            return newui::SyncReturn::Handled;
        });
        connect(model_->onChanged, [this](newui::Model&) {
            showBranch();
            context_->commands->invalidate();
            return newui::SyncReturn::Ignored;
        });
        connect(hostFolder.onStatusChanged, [this](HostFolderController&) {
            hostChanged();
            return newui::SyncReturn::Ignored;
        });
        connect(explorer.explorer()->onDiskChanges, [this](ProjectExplorer&, const newui::FileWatcher::Changes&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(context.documents->onSaved, [this](DocumentsController&, const std::string&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        Command trust;
        trust.id = kTrustCommand;
        trust.run = [this]() { toggleTrust(); };
        trust.enabled = [this]() { return client_ != nullptr; };
        trust.checked = [this]() { return workspace_->gitTrusted(); };
        context.commands->add(userOnly(std::move(trust)));
        context.commands->add(mcpSafe({ "git.refresh", [this]() { refresh(); }, [this]() { return client_ != nullptr; } }));
        context.commands->add(userOnly({ "git.stop", [this]() {
            *actStopped_ = true;
            askpass_->stopCommand();
        }, [this]() { return !model_->action().empty(); } }));
    }

    void GitController::start()
    {
        loop_->postDelayed(this, kFocusPoll, [this]() {
            checkFocus();
            return false;   // repeats
        });
    }

    void GitController::shutdown()
    {
        ++repository_;
        if (actStopped_ != nullptr)
        {
            *actStopped_ = true;
        }
        if (client_ != nullptr)
        {
            client_->stop();
        }
        if (askpass_ != nullptr)
        {
            askpass_->shutdown();
        }
        reader_.stop();
        actor_.stop();
        watcher_.reset();
        client_.reset();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
    }

    void GitController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void GitController::say(const std::string& message) const
    {
        if (context_ != nullptr && context_->status)
        {
            context_->status(message);
        }
    }

    std::string GitController::hostName() const
    {
        return there_ ? hostFolder_->hostName() : std::string();
    }

    void GitController::hostChanged()
    {
        if (!there_ || !hostFolder_->isOpen())
        {
            return;
        }
        if (hostFolder_->agent() != agent_)
        {
            setFolder(std::string(folder_));
            return;
        }
        refresh();   // something was sent, or came
    }

    void GitController::setFolder(const std::string& folder)
    {
        folder_ = folder;
        there_ = !folder.empty() && hostFolder_->isOpen();
        agent_ = there_ ? hostFolder_->agent() : nullptr;
        ++repository_;
        if (client_ != nullptr)
        {
            client_->stop();   // its calls end; a worker's job may still hold it
            client_.reset();
        }
        watcher_.reset();
        waiting_ = reading_ = again_ = false;
        filtersSaid_ = false;
        statusError_.clear();
        lastTook_ = std::chrono::milliseconds(0);
        if (ProjectExplorer* explorer = explorer_->explorer())
        {
            explorer->setFileStates(nullptr);
        }
        context_->documents->tabs().setFileStates(nullptr);
        model_->setNone(folder.empty() ? "No folder is open" : "Looking for a git repository");
        onCommittedChanged(*this);
        if (folder.empty())
        {
            return;
        }
        if (there_)
        {
            setHostFolder(folder);
            return;
        }
        // On the reading thread: a folder may be slow to look at.
        reader_.add([this, folder, asked = repository_, look = !gitLooked_, known = git_, loop = loop_]() {
            const fs::path place = fs::u8path(folder);
            // PATH may have the open folder on it: looked for again for each.
            const fs::path git = git::findGit(build::currentEnvironment(), place);
            std::string version;
            if (!git.empty() && (look || git != known))
            {
                build::ProcessOptions options;
                options.args = { git.u8string(), "--version" };
                options.cwd = git.parent_path();
                std::vector<std::string> lines;
                std::string error;
                build::runAndCapture(options, lines, error);
                version = lines.empty() ? "git doesn't start: " + error : lines.front();
            }
            const git::Found found = git.empty() ? git::Found() : git::findRepository(place);
            loop->post(this, [this, asked, git, version, found]() {
                if (!version.empty())
                {
                    OutputController::append("git: " + version + " (" + git.u8string() + ")");
                }
                if (git.empty() && !gitLooked_)
                {
                    OutputController::append("git: Git not found on PATH");
                }
                gitLooked_ = true;
                git_ = git;
                if (asked == repository_)
                {
                    opened(found);
                }
            });
        });
    }

    void GitController::setHostFolder(const std::string& folder)
    {
        const std::string name = hostFolder_->hostName();
        if (agent_ == nullptr)
        {
            model_->setNone("git runs on " + name + " for this folder: connect first");
            return;
        }
        reader_.add([this, agent = agent_, name, path = hostFolder_->hostPath(), copy = fs::u8path(folder), asked = repository_, loop = loop_]() {
            const auto runner = std::make_shared<remote::HostGit>(agent);
            std::string version;
            std::string unwatched;
            const git::Found found = git::findRepository(*runner, path, copy, version);
            std::shared_ptr<git::Client> client;
            if (found.found)
            {
                client = std::make_shared<git::Client>(runner, found.repository);
                // Before the status is read: what changes after that is told. client's stop() ends it.
                runner->watch(found.repository, [this, loop]() { loop->post(this, [this]() { refresh(); }); }, unwatched);
            }
            loop->post(this, [this, name, asked, version, unwatched, found, client]() {
                if (asked != repository_)
                {
                    return;
                }
                if (!version.empty())
                {
                    OutputController::append("git: " + version + " on " + name);
                }
                if (!unwatched.empty())
                {
                    OutputController::append("git: commits and branches made on " + name + " outside codetools are seen later: " + unwatched);
                }
                if (client == nullptr)
                {
                    opened(found);
                    return;
                }
                use(client);
            });
        });
    }

    void GitController::opened(const git::Found& found)
    {
        const bool missing = !there_ && git_.empty();
        if (missing || !found.found)
        {
            if (!found.problem.empty())
            {
                OutputController::append("git: not used for this folder: " + found.problem);
            }
            model_->setNone(missing ? "Git not found" : found.problem.empty() ? "The folder isn't in a git repository" : found.problem);
            return;
        }
        const std::string local = newui::SpecialFolders::localAppData();
        const fs::path empty = (local.empty() ? fs::temp_directory_path() : fs::u8path(local)) / "codetools" / "git-empty";
        try
        {
            use(std::make_shared<git::Client>(git_, found.repository, empty));
        }
        catch (const std::exception& e)
        {
            OutputController::append(std::string("git: ") + e.what());
            model_->setNone(e.what());
        }
    }

    void GitController::use(std::shared_ptr<git::Client> client)
    {
        client_ = std::move(client);
        client_->setTrusted(workspace_->gitTrusted());
        model_->setReading(client_->repository().root);
        if (!client_->isThere())
        {
            watch(client_->repository());
        }
        readStatus();
    }

    void GitController::watch(const git::Repository& repository)
    {
        newui::FileWatcher::Options options;
        options.recursive = true;
        options.debounce = kRefreshDelay;
        options.ignore = [](const std::string& path) {
            const std::string name = newui::normalizePath(path);
            const auto ends = [&name](const std::string& end) {
                return name.size() >= end.size() && name.compare(name.size() - end.size(), end.size(), end) == 0;
            };
            return ends(".lock") || name.find("/objects/") != std::string::npos || ends("/objects") || name.find("/logs/") != std::string::npos;
        };
        watcher_ = std::make_unique<newui::FileWatcher>(*loop_);
        watcher_->watch(newui::normalizePath(repository.gitDir.u8string()), options);
        if (repository.commonDir != repository.gitDir)
        {
            watcher_->watch(newui::normalizePath(repository.commonDir.u8string()), options);
        }
        connect(watcher_->onChanged, [this](newui::FileWatcher&, const newui::FileWatcher::Changes&) {
            refresh();
            return newui::SyncReturn::Handled;
        });
    }

    void GitController::refresh()
    {
        if (client_ == nullptr || waiting_)
        {
            return;
        }
        waiting_ = true;
        // A repository whose status takes long is asked less often.
        loop_->postDelayed(this, kRefreshDelay + lastTook_, [this, asked = repository_]() {
            if (asked == repository_)
            {
                waiting_ = false;
                readStatus();
            }
            return true;
        });
    }

    void GitController::readStatusNow(newui::Component* owner, std::function<void(const git::Output&, const git::Status*)> done)
    {
        read<StatusRead>(owner, &GitController::askStatus, [this, done = std::move(done)](StatusRead now) {
            statusRead(now);
            done(now.output, now.parsed ? &now.status : nullptr);
        });
    }

    std::size_t GitController::conflictsIn(git::Client& client, const std::string& relative)
    {
        const paths::CheckedPath file = paths::CheckedPath::check((client.repository().root / fs::u8path(relative)).wstring());
        std::error_code ec;
        if (!file.isLocal() || !fs::is_regular_file(file.target(), ec) || fs::file_size(file.target(), ec) > kMaxConflictBytes)
        {
            return 0;
        }
        std::ifstream in(file.target(), std::ios::binary);
        const std::string bytes{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        std::wstring text;
        return git::textOf(bytes, text) ? git::findConflicts(text).size() : 0;
    }

    GitController::StatusRead GitController::askStatus(git::Client& client)
    {
        StatusRead now;
        now.output = client.query(git::statusArguments());
        now.parsed = now.output.ok() && git::parseStatus(now.output.out, now.status);
        if (now.parsed)
        {
            now.states = statesOf(now.status, client.repository().root);
            now.merge = git::readMergeState(client, now.status.branch);
            for (const git::StatusEntry& entry : now.status.entries)
            {
                if (entry.conflicted)
                {
                    now.conflicts[entry.path] = conflictsIn(client, entry.path);
                }
            }
        }
        return now;
    }

    void GitController::readStatus()
    {
        if (client_ == nullptr)
        {
            return;
        }
        if (reading_)
        {
            again_ = true;
            return;
        }
        reading_ = true;
        reader_.add([this, client = client_, asked = repository_, loop = loop_]() {
            const auto started = std::chrono::steady_clock::now();
            const git::ConfigReport config = client->config();
            auto now = std::make_shared<StatusRead>(askStatus(*client));
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
            now->output.out.clear();
            loop->post(this, [this, asked, now, took, filters = config.filters]() {
                if (asked != repository_)
                {
                    return;
                }
                reading_ = false;
                lastTook_ = took;
                if (!client_->trusted() && !filters.empty())
                {
                    sayFiltersOff(filters);
                }
                statusRead(std::move(*now));
                if (again_)
                {
                    again_ = false;
                    refresh();
                }
            });
        });
    }

    void GitController::statusRead(StatusRead now)
    {
        if (!now.parsed)
        {
            const std::string why = now.output.err.empty() ? "git status can't be read" : now.output.err;
            if (why != statusError_)
            {
                statusError_ = why;
                for (const std::string& line : linesOf(why))
                {
                    OutputController::append("git: " + line);
                }
            }
            return;
        }
        statusError_.clear();
        const bool committed = !model_->ready() || model_->status().commit != now.status.commit;
        if (!model_->ready() || model_->status().entries != now.status.entries)
        {
            context_->documents->tabs().setFileStates(now.states);
            if (ProjectExplorer* explorer = explorer_->explorer())
            {
                explorer->setFileStates(now.states);
            }
        }
        model_->setStatus(std::move(now.status), std::move(now.merge), std::move(now.conflicts));
        if (committed)
        {
            onCommittedChanged(*this);
        }
        else
        {
            onStatusRead(*this);
        }
    }

    void GitController::sayFiltersOff(const std::vector<std::string>& filters)
    {
        if (filtersSaid_)
        {
            return;
        }
        filtersSaid_ = true;
        std::string names;
        for (const std::string& name : filters)
        {
            names += (names.empty() ? "" : ", ") + name;
        }
        OutputController::append("git: this repository's own config names programs to filter files with (" + names +
                                 "). They weren't run. To let them: Git > Trust This Folder's Git Settings.");
    }

    void GitController::toggleTrust()
    {
        if (client_ == nullptr)
        {
            return;
        }
        const bool trusted = !workspace_->gitTrusted();
        workspace_->setGitTrusted(trusted);
        client_->setTrusted(trusted);
        filtersSaid_ = false;
        say(trusted ? "This folder's git settings are trusted: its filters may run" : "This folder's git settings aren't trusted");
        context_->commands->invalidate();
        refresh();
        onCommittedChanged(*this);
    }

    void GitController::checkFocus()
    {
        const HWND front = ::GetForegroundWindow();
        DWORD process = 0;
        ::GetWindowThreadProcessId(front, &process);
        const bool focused = process == ::GetCurrentProcessId();
        if (focused && !focused_)
        {
            refresh();
        }
        focused_ = focused;
    }

    void GitController::showBranch()
    {
        std::string text;
        if (model_->ready())
        {
            const git::Status& status = model_->status();
            text = model_->branchText();
            if (status.ahead > 0)
            {
                text += " \xE2\x86\x91" + std::to_string(status.ahead);
            }
            if (status.behind > 0)
            {
                text += " \xE2\x86\x93" + std::to_string(status.behind);
            }
        }
        if (!model_->action().empty())
        {
            text = model_->action() + "...  " + text;
        }
        pane_->setText(text);
    }

    bool GitController::act(GitAction action, std::function<void(bool ok, const std::string& message)> done)
    {
        if (client_ == nullptr)
        {
            say(model_->note().empty() ? "There is no git repository" : model_->note());
            return false;
        }
        if (!model_->action().empty())
        {
            say("git is still busy: " + model_->action());
            return false;
        }
        model_->setAction(action.name);
        actStopped_ = std::make_shared<std::atomic<bool>>(false);
        if (!there_)
        {
            run(std::move(action), std::move(done));
            return true;
        }
        // git there reads the files there. What only the staging area is for doesn't need all of them compared.
        hostFolder_->sendAll(!action.quiet);
        actor_.add([this, gate = hostFolder_->gate(), stopped = actStopped_, asked = repository_, loop = loop_, action = std::move(action), done = std::move(done)]() {
            std::string why;
            const bool ready = gate->wait(*stopped, why);
            loop->post(this, [this, asked, ready, why, action, done]() {
                if (asked == repository_ && ready)
                {
                    run(action, done);
                    return;
                }
                if (asked == repository_)
                {
                    OutputController::append("git: " + action.name + " wasn't started: " + why);
                }
                acted(action, asked == repository_, false, why, done);
            });
        });
        return true;
    }

    void GitController::run(GitAction action, std::function<void(bool ok, const std::string& message)> done)
    {
        const auto options = std::make_shared<git::ActOptions>(actOptions(there_ ? askpass_->hostHooks(hostName()) : askpass_->hooks()));
        actor_.add([this, client = client_, asked = repository_, loop = loop_, options, action = std::move(action), done = std::move(done)]() {
            git::Output last;
            bool ok = true;
            for (std::size_t i = 0; ok && i < action.steps.size(); ++i)
            {
                git::ActOptions step = *options;
                step.input = action.steps[i].input;
                last = client->act(action.steps[i].args, step);
                ok = last.ok();
                if (action.quiet && ok)
                {
                    continue;
                }
                OutputController::append("> " + shownCommand(action.steps[i].args));
                for (const std::string& text : { last.out, last.err })
                {
                    for (const std::string& line : linesOf(text))
                    {
                        OutputController::append(line);
                    }
                }
                if (!ok)
                {
                    OutputController::append("git: " + action.name + " failed" +
                                             (last.started ? " (exit code " + std::to_string(last.exitCode) + ")" : std::string()));
                }
            }
            const std::string message = ok ? std::string() : last.err.empty() ? last.out : last.err;
            loop->post(this, [this, asked, ok, message, action, done]() {
                askpass_->finished();
                if (asked != repository_ || !there_ || action.quiet)
                {
                    acted(action, asked == repository_, ok, message, done);
                    return;
                }
                // What it did to the files is to be here before anybody looks at them.
                hostFolder_->sendAll();
                actor_.add([this, gate = hostFolder_->gate(), stopped = actStopped_, asked, loop = loop_, ok, message, action, done]() {
                    std::string why;
                    gate->wait(*stopped, why);   // it was done all the same: what hinders the copy is said by it
                    loop->post(this, [this, asked, ok, message, action, done]() { acted(action, asked == repository_, ok, message, done); });
                });
            });
        });
    }

    void GitController::acted(const GitAction& action, bool current, bool ok, const std::string& message, const std::function<void(bool ok, const std::string& message)>& done)
    {
        model_->setAction(std::string());
        if (!current)
        {
            return;
        }
        refresh();
        if (!ok || !action.quiet)
        {
            const std::vector<std::string> lines = linesOf(message);
            say(ok ? action.name + " done" : action.name + " failed: " + (lines.empty() ? "see Output" : lines.front()));
        }
        if (done)
        {
            done(ok, message);
        }
    }
}
