#include "BobClassesController.h"

#include "BobService.h"
#include "DocumentsController.h"
#include "ExplorerController.h"

#include <ClassEdits.h>
#include <ExplorerModel.h>
#include <ProjectExplorer.h>

#include <newui/runloop.h>

#include <set>

namespace codetools
{
    using CodeToolsVsix::ProjectExplorer;

    void BobClassesController::bind(IdeContext& context, ExplorerController& explorer, BobService& bob)
    {
        explorer_ = &explorer;
        bob_ = &bob;
        connect(explorer.onFolderChanged, [this](ExplorerController&, const std::string&) {
            folderChanged();
            return newui::SyncReturn::Ignored;
        });
        connect(bob.onChecked, [this](BobService&, const build::BobDiagnostics& diagnostics) {
            checked(diagnostics);
            return newui::SyncReturn::Ignored;
        });
        connect(bob.onDocumentsClosed, [this](BobService&) {
            for (auto it = documents_.begin(); it != documents_.end();)
            {
                it = bob_->document(it->first) == nullptr ? documents_.erase(it) : std::next(it);
            }
            publishSoon();
            return newui::SyncReturn::Ignored;
        });
        if (ProjectExplorer* view = explorer.explorer())
        {
            connect(view->onClassesNow, [this](ProjectExplorer&, const std::vector<std::pair<std::string, std::string>>& buffers) {
                answerClassesNow(buffers);
                return newui::SyncReturn::Handled;
            });
        }
        auto backend = std::make_unique<BobClassEditBackend>();
        connect(backend->onSourceWanted, [this](const BobClassEditBackend&, const std::string& path, const std::string& text,
                                                bobclasses::Source& source, std::string& error) {
            BobService::Reading reading;
            if (bob_->read(path, text, reading, error))
            {
                source.text = text;
                source.types = std::move(reading.types);
                source.outline = std::move(reading.outline);
                if (reading.syntaxError)
                {
                    error = "the file has a syntax error: fix it first";
                }
            }
            return newui::SyncReturn::Handled;
        });
        connect(backend->onRenameWanted, [this](const BobClassEditBackend&, const std::string& path, const std::string& text, std::size_t line,
                                                std::size_t column, const std::string& newName, build::BobRename& renamed, std::string& error) {
            bob_->renameNow(path, text, line, column, newName, renamed, error);
            return newui::SyncReturn::Handled;
        });
        connect(backend->onFolderWanted, [this](const BobClassEditBackend&, BobFolder& folder) {
            folder = bob_->folderForCheck();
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
        wanted_ = false;
        documents_.clear();
        sent_.clear();   // the explorer forgot them with the folder
    }

    void BobClassesController::poll()
    {
        ProjectExplorer* view = explorer_->explorer();
        if (wanted_ || view == nullptr || explorer_->folder().empty() || !view->classesWanted())
        {
            return;
        }
        wanted_ = true;
        if (!bob_->available())
        {
            showNote("No bob classes: " + bob_->whyNot() + ".");
            return;
        }
        bob_->want();
        for (const auto& document : bob_->documents())   // checked before classes were wanted
        {
            bob_->recheck(document.second.path);
        }
    }

    void BobClassesController::showNote(const std::string& note)
    {
        if (ProjectExplorer* view = explorer_->explorer())
        {
            view->setTypesNote(note);
        }
    }

    void BobClassesController::checked(const build::BobDiagnostics& diagnostics)
    {
        if (!wanted_)
        {
            return;
        }
        const std::string key = BobService::key(diagnostics.path);
        if (diagnostics.path.empty() || !bob_->inFolder(diagnostics.path))
        {
            return;   // a tab from elsewhere
        }
        Document& document = documents_[key];
        document.checkedVersion = diagnostics.version;
        document.syntaxError = diagnostics.syntaxError;
        // Also when a module it imports changed: its types may resolve differently now.
        bob_->classes(diagnostics.path, [this, key](bool ok, std::int64_t version, const std::vector<build::BobType>& types) {
            if (ok)
            {
                takeClasses(key, version, types);
            }
        });
    }

    void BobClassesController::takeClasses(const std::string& key, std::int64_t version, const std::vector<build::BobType>& types)
    {
        const auto found = documents_.find(key);
        const BobService::Document* source = bob_->document(key);
        if (found == documents_.end() || source == nullptr || source->version != version || found->second.checkedVersion != version)
        {
            return;   // text sent since: its own answer follows
        }
        Document& document = found->second;
        if (document.syntaxError && document.clean)
        {
            return;   // an answer from the syntax only: the last clean one stays
        }
        document.types = types;
        document.clean = !document.syntaxError;
        publishSoon();
    }

    void BobClassesController::publishSoon()
    {
        if (publishing_)
        {
            return;
        }
        if (loop_ == nullptr)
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
        std::set<std::string> open;
        for (const auto& document : documents_)
        {
            const BobService::Document* source = bob_->document(document.first);
            if (source == nullptr)
            {
                continue;
            }
            open.insert(source->path);
            const auto was = sent_.find(source->path);
            std::vector<classmodel::Type> types = bobclasses::toModel(source->path, document.second.types, isOurs);
            if (was == sent_.end() ? !types.empty() : was->second != types)
            {
                changed[source->path] = std::move(types);
            }
        }
        for (const auto& was : sent_)
        {
            // One that is open and not answered yet (bob was started again): what was shown stays.
            if (open.count(was.first) == 0 && bob_->document(was.first) == nullptr)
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

    void BobClassesController::answerClassesNow(const std::vector<std::pair<std::string, std::string>>& buffers)
    {
        bool any = false;
        for (const auto& buffer : buffers)
        {
            const std::string key = BobService::key(buffer.first);
            BobService::Reading reading;
            std::string error;
            if (key.size() < 4 || key.compare(key.size() - 4, 4, ".bob") != 0 || !bob_->inFolder(buffer.first) ||
                !bob_->read(buffer.first, buffer.second, reading, error))
            {
                continue;
            }
            Document& document = documents_[key];
            if (!reading.syntaxError || !document.clean)
            {
                document.types = std::move(reading.types);
                document.clean = !reading.syntaxError;
                any = true;
            }
        }
        if (any)
        {
            publish();
        }
    }
}
