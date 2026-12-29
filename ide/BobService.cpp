#include "BobService.h"

#include "BuildController.h"
#include "ExplorerController.h"
#include "OutputController.h"

#include <ProjectExplorer.h>
#include <Settings.h>
#include <WorkspaceInfo.h>

#include <build/bobbackend.h>
#include <build/bobserve.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>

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

        std::string normalized(const fs::path& path)
        {
            std::error_code ec;
            const fs::path absolute = fs::absolute(path, ec);
            return (ec ? path : absolute).lexically_normal().generic_u8string();
        }

        std::string nameOf(const std::string& path)
        {
            return fs::u8path(path).filename().u8string();
        }
    }

    std::string BobService::key(const std::string& path)
    {
        return newui::toLowerCase(normalized(fs::u8path(path)));
    }

    void BobService::bind(IdeContext& context, ExplorerController& explorer, BuildController& build)
    {
        context_ = &context;
        explorer_ = &explorer;
        build_ = &build;
        connect(explorer.onFolderChanged, [this](ExplorerController&, const std::string&) {
            folderChanged();
            return newui::SyncReturn::Ignored;
        });
        connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string&) {
            optionsStale_ = true;
            return newui::SyncReturn::Ignored;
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
                return newui::SyncReturn::Ignored;
            });
        }
    }

    void BobService::start()
    {
        loop_ = &newui::RunLoop::current();
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void BobService::shutdown()
    {
        wanted_ = false;
        stopScan();
        versionProcess_.kill();
        versionProcess_.wait();
        stopAnalysis();
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
            loop_ = nullptr;
        }
    }

    void BobService::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void BobService::folderChanged()
    {
        stopScan();
        stopAnalysis();
        const std::string folder = explorer_->folder();
        folder_ = folder.empty() ? std::string() : key(folder) + "/";
        wanted_ = !tabs_.empty();
        scanned_ = false;
        rescan_ = false;
        stale_ = true;
        optionsStale_ = true;
        disk_.clear();
        for (auto& file : quarantined_)
        {
            showStopped(file.first, false);
        }
    }

    bool BobService::inFolder(const std::string& path) const
    {
        return !folder_.empty() && key(path).rfind(folder_, 0) == 0;
    }

    void BobService::want()
    {
        if (!wanted_)
        {
            wanted_ = true;
            poll();
        }
    }

    std::string BobService::whyNot() const
    {
        if (!cannotStart_.empty())
        {
            return cannotStart_;
        }
        return available() ? "bob's files are still being read: try again in a moment"
                           : "this codetools was built without bob (CPPCODETOOLS_BOB_ROOT)";
    }

    bool BobService::available() const
    {
        return build::BobAnalysis::available() ||
               CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kBobAnalysis) == L"separate process";
    }

    std::string BobService::stopped(const std::string& path) const
    {
        const auto found = quarantined_.find(key(path));
        return found != quarantined_.end() ? found->second.note : std::string();
    }

    void BobService::tryAgain(const std::string& path)
    {
        const std::string wanted = key(path);
        if (quarantined_.count(wanted) != 0)
        {
            release(wanted);
            stale_ = true;
            poll();
        }
    }

    void BobService::release(const std::string& key)
    {
        showStopped(key, false);
        quarantined_.erase(key);
        ++revision_;
        onStoppedChanged.syncCall(*this);
    }

    void BobService::showStopped(const std::string& key, bool stopped)
    {
        Quarantined& file = quarantined_.at(key);
        if (file.shown == stopped)
        {
            return;
        }
        file.shown = stopped;
        std::vector<build::Diagnostic> rows;
        if (stopped)
        {
            build::Diagnostic row;
            row.severity = build::Severity::Warning;   // Problems doesn't list notes
            row.file = fs::u8path(file.path);
            row.line = 1;
            row.column = 1;
            row.code = "bob.stopped";
            row.message = file.note;
            row.tool = kStoppedSource;
            rows.push_back(std::move(row));
        }
        build_->setLiveProblems(kStoppedSource, fs::u8path(file.path), std::move(rows));
    }

    bool BobService::quarantine(const build::BobFault& fault)
    {
        const Document* found = fault.path.empty() ? nullptr : document(fault.path);
        if (found == nullptr || found->version != fault.version)
        {
            return false;   // closed, or changed since: the new text gets its chance
        }
        const std::string name = key(found->path);
        Quarantined file;
        file.path = found->path;
        file.hash = std::hash<std::string>()(*found->text);
        switch (fault.kind)
        {
            case build::BobFault::Kind::InternalError:
                file.note = "bob analysis stopped for this file after an internal error in bob";
                break;
            case build::BobFault::Kind::TimeLimit:
                file.note = "bob analysis stopped for this file: " + fault.what;
                break;
            default:
                file.note = "bob analysis stopped for this file after a crash";
                break;
        }
        quarantined_[name] = std::move(file);
        ++revision_;
        showStopped(name, true);
        if (analysis_ != nullptr)
        {
            analysis_->close(found->path);
        }
        documents_.erase(name);
        onStoppedChanged.syncCall(*this);
        return true;
    }

    bool BobService::countCrash()
    {
        ++crashes_;
        if (separate_ || crashes_ < kCrashesHere)
        {
            return false;
        }
        movedOut_ = true;
        optionsStale_ = true;
        return true;
    }

    void BobService::takeFault(const build::BobFault& fault)
    {
        using Kind = build::BobFault::Kind;
        const std::string name = fault.path.empty() ? std::string("a file") : nameOf(fault.path);
        const std::string report = fault.what + (fault.request.empty() ? std::string() : ", in \"" + fault.request + "\"");
        if (fault.kind == Kind::OutOfMemory)
        {
            if (fault.what != failure_)
            {
                failure_ = fault.what;
                OutputController::append("bob: out of memory in bob's front end, on " + name);
            }
            return;
        }
        const bool quarantined = quarantine(fault);
        std::string message;
        if (fault.kind == Kind::InternalError)
        {
            if (!quarantined)
            {
                return;   // said already: what was asked before the file was left out
            }
            message = "bob: internal error in bob's front end on " + name + ", please report it: " + report +
                      ". That file isn't analyzed until its text changes.";
        }
        else
        {
            stopAnalysis();
            if (fault.kind == Kind::Crash)
            {
                message = "bob: bob's front end crashed on " + name + " (" + report + "). ";
                message += fault.dump.empty() ? "No dump could be written" : "Dump: " + fault.dump.u8string();
                message += countCrash() ? ". It crashed twice, so bob analysis runs in a separate process until codetools closes."
                                        : ". The other files are analyzed as before.";
            }
            else if (fault.kind == Kind::TimeLimit)
            {
                message = "bob: bob analysis gave up on " + name + " (" + report + "). The other files are analyzed as before.";
            }
            else
            {
                message = "bob: bob's front end stopped" + (fault.path.empty() ? std::string() : " on " + name) + " (" + report + ").";
            }
            if (separate_ && fault.path.empty() && ++lostProcesses_ >= kMaxLostProcesses)
            {
                cannotStart_ = "bobc --serve doesn't run (see Output)";
                message += " It keeps failing: bob analysis is off until codetools starts again.";
            }
        }
        say(message);
        stale_ = true;
        poll();
        onDocumentsClosed.syncCall(*this);   // the quarantined one
    }

    void BobService::takeCheckFaults()
    {
        for (const build::BobFault& fault : checkFaults_->take())
        {
            if (fault.kind != build::BobFault::Kind::Crash)
            {
                OutputController::append("bob: checking a class edit failed: " + fault.what);
                continue;
            }
            std::string message = "bob: bob's front end crashed while checking a class edit (" + fault.what + "). ";
            message += fault.dump.empty() ? "No dump could be written" : "Dump: " + fault.dump.u8string();
            message += countCrash() ? ". It crashed twice, so bob analysis runs in a separate process until codetools closes." : ".";
            say(message);
        }
    }

    build::BobContainment BobService::containment(std::function<void(const build::BobFault&)> onFault) const
    {
        build::BobContainment out;
        out.dumpFolder = crashFolder_;
        out.timeLimit = timeLimit_;
        out.onFault = std::move(onFault);
        return out;
    }

    BobFolder BobService::folderForCheck() const
    {
        BobFolder out;
        out.options = options_;
        out.separateProcess = separate_;
        out.bobc = bobc_;
        out.containment = containment([faults = checkFaults_](const build::BobFault& fault) { faults->put(fault); });
        for (const auto& document : documents_)
        {
            out.files[document.second.path] = BobFolder::File{ document.second.text, document.second.options };
        }
        return out;
    }

    void BobService::recheck(const std::string& path)
    {
        if (running())
        {
            analysis_->checkFirst(path);
        }
    }

    void BobService::poll()
    {
        if (loop_ == nullptr)
        {
            return;
        }
        takeCheckFaults();
        if (!wanted_ || !available())
        {
            return;
        }
        if (scanCancel_ == nullptr && (!scanned_ || rescan_))
        {
            rescan_ = false;
            scan();
        }
        if (!scanned_)
        {
            return;   // checked now, programs would miss the modules still to be read
        }
        if (const std::uint64_t version = build_->session().version(); version != buildVersion_)
        {
            buildVersion_ = version;
            optionsStale_ = true;   // the profile, bob.json5
        }
        if (const unsigned version = WorkspaceInfo::instance().unsavedVersion(); version != unsavedVersion_)
        {
            unsavedVersion_ = version;
            stale_ = true;
        }
        if (stale_ || optionsStale_)
        {
            sync();
        }
    }

    void BobService::scan()
    {
        if (scanThread_.joinable())
        {
            scanThread_.join();
        }
        if (folder_.empty())
        {
            scanned_ = true;   // only tabs
            return;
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
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
                {
                    text.erase(0, 3);   // as the editors have it
                }
                const std::string path = normalized(it->path());
                (*found)[newui::toLowerCase(path)] = { path, std::make_shared<const std::string>(std::move(text)) };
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
                poll();
            });
        });
    }

    void BobService::stopScan()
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

    void BobService::refreshOptions()
    {
        optionsStale_ = false;
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build_->session().backend());
        const build::bob::Project project = bob != nullptr ? bob->project() : build::bob::Project{};
        build::BobOptions options;
        for (const fs::path& folder : project.moduleFolders)
        {
            options.modulePaths.push_back(folder.u8string());
        }
        const std::string profile = build_->session().selected();
        if (bob != nullptr && !profile.empty())
        {
            options.modulePaths.push_back(project.moduleDir(profile).u8string());
        }
        bobc_ = bob != nullptr ? bob->bobc() : fs::path();
        if (bobc_.empty())
        {
            std::string looked;
            bobc_ = build::bob::findBobc(project, fs::path(CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kBobRoot)), looked);
        }
        const CodeToolsVsix::Settings& settings = CodeToolsVsix::Settings::instance();
        const bool separate = movedOut_ || settings.getString(CodeToolsVsix::Settings::kBobAnalysis) == L"separate process";
        const std::chrono::milliseconds limit = std::chrono::seconds(settings.getInt(CodeToolsVsix::Settings::kBobTimeLimit, 1, 3600));
        if (!separate)
        {
            compareFrontEnds();
        }
        const bool same = options.modulePaths == options_.modulePaths && separate == separate_ && limit == timeLimit_ &&
                          (!separate || bobc_ == bobcServing_);
        options_ = std::move(options);
        separate_ = separate;
        timeLimit_ = limit;
        if (!same)
        {
            bobcServing_ = bobc_;
            if (lostProcesses_ < kMaxLostProcesses)
            {
                cannotStart_.clear();
            }
            stopAnalysis();
            return;
        }
        for (auto it = documents_.begin(); it != documents_.end();)
        {
            const std::optional<build::BobOptions> own = ownOptions(it->second.path);
            const bool as = own.has_value() == it->second.options.has_value() &&
                            (!own || (own->profile == it->second.options->profile && own->entry == it->second.options->entry));
            if (as)
            {
                ++it;
                continue;
            }
            if (running())
            {
                analysis_->close(it->second.path);   // sync() opens it again
            }
            it = documents_.erase(it);
        }
    }

    std::optional<build::BobOptions> BobService::ownOptions(const std::string& path) const
    {
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build_->session().backend());
        if (bob == nullptr)
        {
            return std::nullopt;
        }
        const std::string wanted = key(path);
        for (const build::bob::Target& target : bob->project().targets)
        {
            const bool uefi = target.kind == build::bob::TargetKind::Uefi;
            if ((uefi || target.kind == build::bob::TargetKind::Freestanding) && key(target.main.u8string()) == wanted)
            {
                build::BobOptions out = options_;
                out.profile = uefi ? "uefi" : "freestanding";
                out.entry = target.entry;
                return out;
            }
        }
        return std::nullopt;
    }

    void BobService::compareFrontEnds()
    {
        std::error_code ec;
        const auto time = bobc_.empty() ? fs::file_time_type() : fs::last_write_time(bobc_, ec);
        const std::string stamp = bobc_.u8string() + "|" + std::to_string(time.time_since_epoch().count());
        if (bobc_.empty() || ec || stamp == bobcChecked_)
        {
            return;
        }
        bobcChecked_ = stamp;
        versionProcess_.kill();
        versionProcess_.wait();
        build::ProcessOptions options;
        options.args = { bobc_.u8string(), "--version" };
        const auto id = std::make_shared<std::string>();   // the process's worker writes it, then hands it over
        std::string error;
        versionProcess_.start(
            options,
            [id](const std::string& line) {
                const std::string found = build::frontEndIdIn(line);
                *id = found.empty() ? *id : found;
            },
            [this, id, stamp, loop = loop_, bobc = bobc_.u8string()](int) {
                loop->post(this, [this, id, stamp, bobc]() {
                    const std::string ours = build::BobAnalysis::frontEndId();
                    if (stamp == bobcChecked_ && *id != ours)
                    {
                        say("bob: the editor and " + bobc + " come from different bob sources (front end " + ours + " and " +
                            (id->empty() ? std::string("an older one") : *id) + "), so they may disagree about a program. Rebuild the older one.");
                    }
                });
            },
            error);
    }

    void BobService::say(const std::string& message)
    {
        OutputController::append(message);
        if (context_->status)
        {
            context_->status(message);
        }
    }

    void BobService::later(std::uint64_t run, std::function<void()> call)
    {
        loop_->post(this, [this, run, call = std::move(call)]() {
            if (run == run_)
            {
                call();
            }
        });
    }

    bool BobService::restart()
    {
        if (!cannotStart_.empty())
        {
            return false;   // until the settings or the project say something else
        }
        const std::uint64_t run = ++run_;
        ++revision_;
        std::string error;
        if (separate_ && bobc_.empty())
        {
            error = "no bobc found to run bob analysis in a separate process (Options > Build > Tools and Directories > bob root)";
        }
        else
        {
            analysis_ = build::makeBobFrontEnd(separate_, bobc_);
            analysis_->start(
                options_,
                [this, run](const build::BobDiagnostics& diagnostics) {
                    later(run, [this, diagnostics]() {
                        const Document* checked = document(diagnostics.path);
                        if (checked != nullptr && checked->version == diagnostics.version)
                        {
                            onChecked.syncCall(*this, diagnostics);
                        }
                    });
                },
                containment([this, run](const build::BobFault& fault) { later(run, [this, fault]() { takeFault(fault); }); }), error);
        }
        if (!running())
        {
            cannotStart_ = error;
            say("bob: " + error);
            return false;
        }
        if (separate_)
        {
            OutputController::append("bob: " + bobc_.u8string() + " --serve started, for bob analysis");
        }
        return true;
    }

    void BobService::stopAnalysis()
    {
        ++run_;
        ++revision_;
        if (analysis_ != nullptr)
        {
            analysis_->stop();
            analysis_.reset();
        }
        documents_.clear();
    }

    void BobService::setTabs(const std::map<std::string, Text>& tabs)
    {
        tabs_.clear();
        for (const auto& tab : tabs)
        {
            tabs_[key(tab.first)] = { normalized(fs::u8path(tab.first)), tab.second };
        }
        stale_ = true;
        if (!tabs_.empty())
        {
            wanted_ = true;
        }
        poll();
    }

    const BobService::Document* BobService::document(const std::string& path) const
    {
        const auto found = documents_.find(key(path));
        return found != documents_.end() ? &found->second : nullptr;
    }

    void BobService::sync()
    {
        if (optionsStale_)
        {
            refreshOptions();
        }
        stale_ = false;
        Texts now = disk_;
        for (const auto& buffer : WorkspaceInfo::instance().unsavedTexts())
        {
            if (buffer.second != nullptr && isBobFile(buffer.first) && inFolder(buffer.first))
            {
                now[key(buffer.first)] = { normalized(fs::u8path(buffer.first)), buffer.second };
            }
        }
        for (const auto& tab : tabs_)
        {
            now[tab.first] = tab.second;
        }
        std::vector<std::string> changed;
        for (const auto& file : quarantined_)
        {
            const auto found = now.find(file.first);
            if (found == now.end())
            {
                showStopped(file.first, false);   // closed, deleted or another folder's: the same text stays quarantined
            }
            else if (std::hash<std::string>()(*found->second.second) != file.second.hash)
            {
                changed.push_back(file.first);
            }
            else
            {
                showStopped(file.first, true);
                now.erase(found);
            }
        }
        for (const std::string& file : changed)
        {
            release(file);
        }
        if (now.empty() && documents_.empty())
        {
            return;   // no bob here: no thread
        }
        if (!running() && !restart())
        {
            return;
        }
        bool closed = false;
        for (auto it = documents_.begin(); it != documents_.end();)
        {
            if (now.count(it->first) == 0)
            {
                analysis_->close(it->second.path);
                it = documents_.erase(it);
                ++revision_;
                closed = true;
            }
            else
            {
                ++it;
            }
        }
        std::set<std::string> opened;
        for (const auto& file : now)
        {
            if (documents_.count(file.first) == 0)
            {
                opened.insert(file.first);
            }
            setText(file.second.first, file.second.second);
        }
        for (const auto& tab : tabs_)
        {
            if (opened.count(tab.first) != 0)
            {
                analysis_->checkFirst(tab.second.first);
            }
        }
        if (closed)
        {
            onDocumentsClosed.syncCall(*this);
        }
    }

    void BobService::setText(const std::string& path, const Text& text)
    {
        Document& document = documents_[key(path)];
        if (document.version != 0 && (document.text == text || *document.text == *text))
        {
            return;
        }
        const bool fresh = document.version == 0;
        document.version = nextVersion_++;
        document.text = text;
        ++revision_;
        if (fresh)
        {
            document.path = path;
            document.options = ownOptions(path);
            analysis_->open(path, *text, document.version, document.options ? &*document.options : nullptr);
        }
        else
        {
            analysis_->change(document.path, *text, document.version);
        }
    }

    void BobService::definition(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::DefinitionHandler handler)
    {
        if (!running())
        {
            handler(false, {});
            return;
        }
        analysis_->definition(normalized(fs::u8path(path)), line, column, [this, run = run_, handler](bool ok, const std::vector<build::BobLocation>& found) {
            later(run, [handler, ok, found]() { handler(ok, found); });
        });
    }

    void BobService::hover(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::HoverHandler handler)
    {
        if (!running())
        {
            handler(false, std::nullopt);
            return;
        }
        analysis_->hover(normalized(fs::u8path(path)), line, column, [this, run = run_, handler](bool ok, const std::optional<build::BobHover>& found) {
            later(run, [handler, ok, found]() { handler(ok, found); });
        });
    }

    void BobService::outline(const std::string& path, build::BobFrontEnd::OutlineHandler handler)
    {
        if (!running())
        {
            handler(false, 0, {});
            return;
        }
        analysis_->outline(normalized(fs::u8path(path)),
                          [this, run = run_, handler](bool ok, std::int64_t version, const std::vector<build::BobOutlineItem>& found) {
                              later(run, [handler, ok, version, found]() { handler(ok, version, found); });
                          });
    }

    void BobService::semanticTokens(const std::string& path, build::BobFrontEnd::TokensHandler handler)
    {
        if (!running())
        {
            handler(false, 0, {});
            return;
        }
        analysis_->semanticTokens(normalized(fs::u8path(path)),
                                  [this, run = run_, handler](bool ok, std::int64_t version, const std::vector<build::BobToken>& found) {
                                      later(run, [handler, ok, version, found]() { handler(ok, version, found); });
                                  });
    }

    void BobService::classes(const std::string& path, build::BobFrontEnd::ClassesHandler handler)
    {
        if (!running())
        {
            handler(false, 0, {});
            return;
        }
        analysis_->classes(normalized(fs::u8path(path)),
                          [this, run = run_, handler](bool ok, std::int64_t version, const std::vector<build::BobType>& found) {
                              later(run, [handler, ok, version, found]() { handler(ok, version, found); });
                          });
    }

    void BobService::complete(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::CompleteHandler handler)
    {
        if (!running())
        {
            handler(false, 0, build::BobRange{}, std::string(), {});
            return;
        }
        analysis_->complete(normalized(fs::u8path(path)), line, column,
                           [this, run = run_, handler](bool ok, std::int64_t version, const build::BobRange& range, const std::string& receiver,
                                                       const std::vector<build::BobCompletion>& items) {
                               later(run, [handler, ok, version, range, receiver, items]() { handler(ok, version, range, receiver, items); });
                           });
    }

    void BobService::references(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::ReferencesHandler handler)
    {
        if (!running())
        {
            handler(false, {});
            return;
        }
        analysis_->references(normalized(fs::u8path(path)), line, column, [this, run = run_, handler](bool ok, const build::BobReferences& found) {
            later(run, [handler, ok, found]() { handler(ok, found); });
        });
    }

    void BobService::prepareRename(const std::string& path, std::size_t line, std::size_t column, build::BobFrontEnd::PrepareRenameHandler handler)
    {
        if (!running())
        {
            handler(false, {});
            return;
        }
        analysis_->prepareRename(normalized(fs::u8path(path)), line, column, [this, run = run_, handler](bool ok, const build::BobPrepareRename& prepared) {
            later(run, [handler, ok, prepared]() { handler(ok, prepared); });
        });
    }

    bool BobService::current(const build::BobRename& renamed) const
    {
        for (const build::BobFileEdits& file : renamed.files)
        {
            const Document* known = document(file.path);
            if (known == nullptr || known->version != file.version)
            {
                return false;
            }
        }
        return true;
    }

    void BobService::rename(const std::string& path, std::size_t line, std::size_t column, const std::string& newName,
                            build::BobFrontEnd::RenameHandler handler)
    {
        if (!running())
        {
            handler(false, {});
            return;
        }
        analysis_->rename(normalized(fs::u8path(path)), line, column, newName, [this, run = run_, handler](bool ok, const build::BobRename& renamed) {
            later(run, [this, handler, ok, renamed]() {
                if (ok && !current(renamed))
                {
                    build::BobRename changed;
                    changed.refusal = build::BobRefusal{ "rename.changed", "a file changed while the rename was worked out: try again", std::nullopt };
                    handler(true, changed);
                    return;
                }
                handler(ok, renamed);
            });
        });
    }

    bool BobService::renameNow(const std::string& path, const std::string& text, std::size_t line, std::size_t column, const std::string& newName,
                               build::BobRename& renamed, std::string& error)
    {
        want();
        sync();
        const Document* known = document(path);
        if (!running() || known == nullptr)
        {
            error = running() ? "bob hasn't read that file yet: try again in a moment" : whyNot();
            return false;
        }
        if (*known->text != text)
        {
            setText(known->path, std::make_shared<const std::string>(text));
            stale_ = true;
        }
        struct Answer
        {
            std::mutex mutex;
            std::condition_variable wake;
            bool done = false;
            bool ok = false;
            build::BobRename renamed;
        };
        const auto answer = std::make_shared<Answer>();   // a late answer still has somewhere to go
        analysis_->rename(normalized(fs::u8path(path)), line, column, newName, [answer](bool ok, const build::BobRename& found) {
            std::lock_guard lock(answer->mutex);
            answer->ok = ok;
            answer->renamed = found;
            answer->done = true;
            answer->wake.notify_all();
        });
        std::unique_lock lock(answer->mutex);
        if (!answer->wake.wait_for(lock, kAnswerWait, [&answer]() { return answer->done; }))
        {
            error = "bob's files are still being read: try again in a moment";
            return false;
        }
        if (!answer->ok)
        {
            error = "bob's front end failed on the rename (see Output)";
            return false;
        }
        if (answer->renamed.refusal)
        {
            const build::BobRefusal& refusal = *answer->renamed.refusal;
            error = refusal.message + (refusal.code.empty() ? "" : " [" + refusal.code + "]");
            return false;
        }
        renamed = std::move(answer->renamed);
        return true;
    }

    bool BobService::read(const std::string& path, const std::string& text, Reading& reading, std::string& error)
    {
        want();
        if (!running())
        {
            error = whyNot();
            return false;
        }
        const auto stopped = quarantined_.find(key(path));
        if (stopped != quarantined_.end() && stopped->second.hash == std::hash<std::string>()(text))
        {
            error = stopped->second.note;
            return false;
        }
        setText(normalized(fs::u8path(path)), std::make_shared<const std::string>(text));
        stale_ = true;   // the next poll puts back what the buffers say, if that is something else
        struct Answers
        {
            std::mutex mutex;
            std::condition_variable wake;
            std::size_t left = 3;
            bool ok = true;
            Reading reading;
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
        const std::string name = normalized(fs::u8path(path));
        analysis_->diagnostics(name, [answers, done](bool ok, const build::BobDiagnostics& found) {
            done(ok, [&]() { answers->reading.syntaxError = found.syntaxError; });
        });
        analysis_->classes(name, [answers, done](bool ok, std::int64_t, const std::vector<build::BobType>& types) {
            done(ok, [&]() { answers->reading.types = types; });
        });
        analysis_->outline(name, [answers, done](bool ok, std::int64_t, const std::vector<build::BobOutlineItem>& items) {
            done(ok, [&]() { answers->reading.outline = items; });
        });
        std::unique_lock lock(answers->mutex);
        if (!answers->wake.wait_for(lock, kAnswerWait, [&answers]() { return answers->left == 0; }))
        {
            error = "bob's files are still being read: try again in a moment";
            return false;
        }
        if (!answers->ok)
        {
            error = "bob's front end failed on this file (see Output)";
            return false;
        }
        reading = std::move(answers->reading);
        return true;
    }
}
