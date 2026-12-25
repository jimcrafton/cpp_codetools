#include "BobClassesController.h"

#include "BuildController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "OutputController.h"

#include <ClassEdits.h>
#include <ExplorerModel.h>
#include <ProjectExplorer.h>
#include <Settings.h>
#include <WorkspaceInfo.h>

#include <cpptools/projectindex.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace codetools
{
    namespace fs = std::filesystem;
    using CodeToolsVsix::ProjectExplorer;
    using CodeToolsVsix::WorkspaceInfo;

    namespace
    {
        bool isBobFile(const std::string& path)
        {
            return newui::toLowerCase(fs::u8path(path).extension().u8string()) == ".bob";
        }

        std::string normalized(const std::string& path)
        {
            return cpptools::ProjectIndex::normalizePath(path);
        }
    }

    void BobClassesController::bind(IdeContext& context, ExplorerController& explorer, BuildController& build)
    {
        context_ = &context;
        explorer_ = &explorer;
        build_ = &build;
        connect(explorer.onFolderChanged, [this](ExplorerController&, const std::string&) {
            folderChanged();
            return newui::SyncReturn::Handled;
        });
        connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string&) {
            setupStale_ = true;
            return newui::SyncReturn::Handled;
        });
        if (ProjectExplorer* view = explorer.explorer())
        {
            connect(view->onDiskChanges, [this](ProjectExplorer&, const newui::FileWatcher::Changes& changes) {
                bool ours = false;
                for (const newui::FileWatcher::Change& change : changes)
                {
                    // A folder that came, went or was renamed, or lost events, may have taken .bob files with it.
                    ours = ours || isBobFile(change.path) || isBobFile(change.oldPath) ||
                           (change.action != newui::FileWatcher::Action::Modified && fs::u8path(change.path).extension().empty()) ||
                           change.action == newui::FileWatcher::Action::Overflow;
                }
                if (ours && (scanned_ || scanCancel_ != nullptr))
                {
                    rescan_ = true;
                }
                return newui::SyncReturn::Handled;
            });
            connect(view->onClassesNow, [this](ProjectExplorer&, const std::vector<std::pair<std::string, std::string>>& buffers) {
                answerClassesNow(buffers);
                return newui::SyncReturn::Handled;
            });
        }
        auto backend = std::make_unique<BobClassEditBackend>();
        connect(backend->onSourceWanted, [this](const BobClassEditBackend&, const std::string& path, const std::string& text,
                                                bobclasses::Source& source, std::string& error) {
            bool syntaxError = false;
            if (answersFor(path, text, source, syntaxError, error) && syntaxError)
            {
                error = "the file has a syntax error: fix it first";
            }
            return newui::SyncReturn::Handled;
        });
        connect(backend->onFolderWanted, [this](const BobClassEditBackend&, BobFolder& folder) {
            folder.setup = setup_;
            for (const auto& document : documents_)
            {
                folder.files[document.first] = BobFolder::File{ document.second.text, document.second.options };
            }
            return newui::SyncReturn::Handled;
        });
        context.documents->classEdits().addBackend(std::move(backend));
    }

    void BobClassesController::start()
    {
        loop_ = &newui::RunLoop::current();
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void BobClassesController::shutdown()
    {
        stopScan();
        stopServer();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
            loop_ = nullptr;
        }
    }

    void BobClassesController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void BobClassesController::folderChanged()
    {
        stopScan();
        stopServer();
        const std::string folder = explorer_->folder();
        folder_ = folder.empty() ? std::string() : newui::toLowerCase(normalized(folder)) + "/";
        wanted_ = false;
        scanned_ = false;
        rescan_ = false;
        stale_ = true;
        setupStale_ = true;
        failedKey_.clear();
        disk_.clear();
        sent_.clear();   // the explorer forgot them with the folder
    }

    bool BobClassesController::inFolder(const std::string& path) const
    {
        return !folder_.empty() && newui::toLowerCase(path).rfind(folder_, 0) == 0;
    }

    void BobClassesController::poll()
    {
        ProjectExplorer* view = explorer_->explorer();
        if (view == nullptr || folder_.empty() || (!wanted_ && !view->classesWanted()))
        {
            return;
        }
        wanted_ = true;
        if (scanCancel_ == nullptr && (!scanned_ || rescan_))
        {
            rescan_ = false;
            scan();
        }
        if (!scanned_)
        {
            return;
        }
        if (const std::uint64_t version = build_->session().version(); version != buildVersion_)
        {
            buildVersion_ = version;
            setupStale_ = true;   // the profile, bob.json5
        }
        if (const unsigned version = WorkspaceInfo::instance().unsavedVersion(); version != unsavedVersion_)
        {
            unsavedVersion_ = version;
            stale_ = true;
        }
        if (stale_ || setupStale_ || (server_ != nullptr && !server_->running()))
        {
            syncDocuments();
        }
    }

    void BobClassesController::scan()
    {
        if (scanThread_.joinable())
        {
            scanThread_.join();
        }
        const auto cancel = std::make_shared<std::atomic<bool>>(false);
        scanCancel_ = cancel;
        scanThread_ = std::thread([this, cancel, loop = loop_, root = explorer_->folder()]() {
            auto found = std::make_shared<Texts>();
            std::error_code ec;
            fs::recursive_directory_iterator it(fs::u8path(root), fs::directory_options::skip_permission_denied, ec);
            for (; !ec && it != fs::recursive_directory_iterator() && found->size() < kMaxFiles && !cancel->load(); it.increment(ec))
            {
                const std::string name = it->path().filename().u8string();
                std::error_code typeEc;
                if (it->is_directory(typeEc))
                {
                    if (name.empty() || name.front() == '.' || CodeToolsVsix::isSkippedExplorerFolder(name))
                    {
                        it.disable_recursion_pending();
                    }
                    continue;
                }
                if (!isBobFile(name))
                {
                    continue;
                }
                std::ifstream in(it->path(), std::ios::binary);
                (*found)[normalized(it->path().generic_u8string())] = std::make_shared<const std::string>(
                    std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
            }
            loop->post(this, [this, cancel, found]() {
                if (scanCancel_ != cancel)
                {
                    return;   // another folder's
                }
                scanCancel_.reset();
                disk_ = std::move(*found);
                scanned_ = true;
                stale_ = true;
            });
        });
    }

    void BobClassesController::stopScan()
    {
        if (scanCancel_ != nullptr)
        {
            scanCancel_->store(true);
            scanCancel_.reset();
        }
        if (scanThread_.joinable())
        {
            scanThread_.join();
        }
    }

    bool BobClassesController::ensureServer()
    {
        if (setupStale_)
        {
            setupStale_ = false;
            BobServeSetup setup = bobServeSetup(*build_);
            if (setup.key() != setup_.key())
            {
                stopServer();
                failedKey_.clear();
            }
            setup_ = std::move(setup);
        }
        if (server_ != nullptr && server_->running())
        {
            return true;
        }
        const std::string key = setup_.key();
        if (server_ != nullptr)
        {
            failedKey_ = key;   // it ended by itself, and would likely do so again: until the build or bobc changes
        }
        if (setup_.bobc.empty() || key == failedKey_)
        {
            return false;
        }
        stopServer();
        server_ = std::make_unique<build::BobServer>();
        const std::uint64_t run = ++serverRun_;
        std::string error;
        const bool started = server_->start(
            setup_.bobc, setup_.options,
            [this, run, loop = loop_](const build::BobDiagnostics& diagnostics) {
                const std::string path = diagnostics.path;
                const std::int64_t version = diagnostics.version;
                const bool syntaxError = build::hasSyntaxError(diagnostics);
                loop->post(this, [this, run, path, version, syntaxError]() {
                    const auto found = documents_.find(path);
                    if (run != serverRun_ || found == documents_.end() || found->second.version != version)
                    {
                        return;
                    }
                    found->second.checkedVersion = version;
                    found->second.syntaxError = syntaxError;
                    askClasses(path);   // also when a module it imports changed: its types may resolve differently now
                });
            },
            [this, run, key, loop = loop_](int code) {
                loop->post(this, [this, run, key, code]() {
                    if (run == serverRun_)
                    {
                        failedKey_ = key;
                        OutputController::append("bob: the class view's bobc --serve stopped (exit code " + std::to_string(code) + ")");
                    }
                });
            },
            error);
        if (!started)
        {
            server_.reset();
            failedKey_ = key;
            OutputController::append("bob: no classes: can't start " + setup_.bobc.u8string() + " --serve: " + error);
        }
        return started;
    }

    void BobClassesController::stopServer()
    {
        ++serverRun_;
        if (server_ != nullptr)
        {
            server_->stop();
            server_.reset();
        }
        documents_.clear();
    }

    void BobClassesController::syncDocuments()
    {
        stale_ = false;
        Texts now = disk_;
        for (const auto& buffer : WorkspaceInfo::instance().unsavedTexts())
        {
            if (buffer.second != nullptr && isBobFile(buffer.first) && inFolder(buffer.first))
            {
                now[buffer.first] = buffer.second;
            }
        }
        if (now.empty() && documents_.empty())
        {
            showNote({});
            return;   // no bob here: no server
        }
        if (!ensureServer())
        {
            showNote(setup_.bobc.empty() ? "No bob classes: bobc.exe isn't found. Set the bob root in Tools > Options > Tools and Directories."
                                         : "bob classes aren't kept up to date: bobc --serve isn't running (see Output).");
            return;   // what was shown stays
        }
        showNote({});
        for (auto it = documents_.begin(); it != documents_.end();)
        {
            if (now.count(it->first) == 0)
            {
                server_->close(it->first);
                it = documents_.erase(it);
                publishSoon();
            }
            else
            {
                ++it;
            }
        }
        for (const auto& file : now)
        {
            sendText(file.first, file.second);
        }
    }

    void BobClassesController::showNote(const std::string& note)
    {
        if (ProjectExplorer* view = explorer_->explorer())
        {
            view->setTypesNote(note);
        }
    }

    void BobClassesController::sendText(const std::string& path, const std::shared_ptr<const std::string>& text)
    {
        const auto found = documents_.find(path);
        if (found == documents_.end())
        {
            Document& document = documents_[path];
            document.version = 1;
            document.text = text;
            build::BobServeOptions options;
            if (bobServeOptionsFor(*build_, path, setup_.options, options))
            {
                document.options = options;
            }
            server_->open(path, *text, document.version, document.options ? &*document.options : nullptr);
        }
        else if (*found->second.text != *text)
        {
            found->second.text = text;
            server_->change(path, *text, ++found->second.version);
        }
    }

    void BobClassesController::askClasses(const std::string& path)
    {
        server_->classes(path, [this, path, run = serverRun_, loop = loop_](bool ok, std::int64_t version, const std::vector<build::BobType>& types) {
            if (!ok)
            {
                return;
            }
            loop->post(this, [this, path, run, version, types]() {
                if (run == serverRun_)
                {
                    takeClasses(path, version, types);
                }
            });
        });
    }

    void BobClassesController::takeClasses(const std::string& path, std::int64_t version, const std::vector<build::BobType>& types)
    {
        const auto found = documents_.find(path);
        if (found == documents_.end() || found->second.version != version || found->second.checkedVersion != version)
        {
            return;   // text sent since: its own answer follows
        }
        Document& document = found->second;
        if (document.syntaxError && document.clean)
        {
            return;   // an answer from the syntax only: the last clean one stays
        }
        document.types = types;
        document.answered = true;
        document.clean = !document.syntaxError;
        publishSoon();
    }

    void BobClassesController::publishSoon()
    {
        if (publishing_)
        {
            return;
        }
        publishing_ = true;
        loop_->postDelayed(this, kPublishPause, [this]() {
            publishing_ = false;
            publish();
            return true;
        });
    }

    void BobClassesController::publish()
    {
        ProjectExplorer* view = explorer_->explorer();
        if (view == nullptr)
        {
            return;
        }
        std::set<std::string> ours;
        for (const auto& document : documents_)
        {
            for (const build::BobType& type : document.second.types)
            {
                ours.insert(bobclasses::typeId(type));
            }
        }
        const auto isOurs = [&ours](const std::string& id) { return ours.count(id) != 0; };
        std::map<std::string, std::vector<classmodel::Type>> changed;
        for (const auto& document : documents_)
        {
            const auto was = sent_.find(document.first);
            if (!document.second.answered)
            {
                continue;   // a server started again hasn't said yet: what was shown stays
            }
            std::vector<classmodel::Type> types = bobclasses::toModel(document.first, document.second.types, isOurs);
            if (was == sent_.end() ? !types.empty() : was->second != types)
            {
                changed[document.first] = std::move(types);
            }
        }
        for (const auto& was : sent_)
        {
            if (documents_.count(was.first) == 0)
            {
                changed[was.first] = {};
            }
        }
        for (const auto& file : changed)
        {
            if (file.second.empty())
            {
                sent_.erase(file.first);
            }
            else
            {
                sent_[file.first] = file.second;
            }
        }
        view->provideTypes("bob", std::move(changed));
    }

    bool BobClassesController::answersFor(const std::string& path, const std::string& text, bobclasses::Source& source, bool& syntaxError,
                                          std::string& error)
    {
        if (server_ == nullptr || !server_->running())
        {
            error = "bobc isn't running";
            return false;
        }
        sendText(path, std::make_shared<const std::string>(text));
        struct Answers
        {
            std::mutex mutex;
            std::condition_variable wake;
            std::size_t left = 3;
            bool ok = true;
            bobclasses::Source source;
            bool syntaxError = false;
        };
        const auto answers = std::make_shared<Answers>();   // a late answer still has somewhere to go
        const auto done = [answers](bool ok, const std::function<void()>& take) {
            std::lock_guard lock(answers->mutex);
            if (ok)
            {
                take();
            }
            answers->ok = answers->ok && ok;
            --answers->left;
            answers->wake.notify_all();
        };
        server_->diagnostics(path, [answers, done](bool ok, const build::BobDiagnostics& found) {
            done(ok, [&]() { answers->syntaxError = build::hasSyntaxError(found); });
        });
        server_->classes(path, [answers, done](bool ok, std::int64_t, const std::vector<build::BobType>& types) {
            done(ok, [&]() { answers->source.types = types; });
        });
        server_->outline(path, [answers, done](bool ok, std::int64_t, const std::vector<build::BobOutlineItem>& items) {
            done(ok, [&]() { answers->source.outline = items; });
        });
        std::unique_lock lock(answers->mutex);
        if (!answers->wake.wait_for(lock, kAnswerWait, [&answers]() { return answers->left == 0; }))
        {
            error = "bobc is still reading the folder: try again in a moment";
            return false;
        }
        if (!answers->ok)
        {
            error = "bobc didn't answer";
            return false;
        }
        source = std::move(answers->source);
        source.text = text;
        syntaxError = answers->syntaxError;
        return true;
    }

    void BobClassesController::answerClassesNow(const std::vector<std::pair<std::string, std::string>>& buffers)
    {
        bool any = false;
        for (const auto& buffer : buffers)
        {
            const std::string path = normalized(fs::u8path(buffer.first).generic_u8string());
            bobclasses::Source source;
            bool syntaxError = false;
            std::string error;
            if (!isBobFile(path) || !inFolder(path) || !answersFor(path, buffer.second, source, syntaxError, error))
            {
                continue;
            }
            Document& document = documents_[path];
            if (!syntaxError || !document.clean)
            {
                document.types = std::move(source.types);
                document.answered = true;
                document.clean = !syntaxError;
                any = true;
            }
        }
        if (any)
        {
            publish();
        }
    }
}
