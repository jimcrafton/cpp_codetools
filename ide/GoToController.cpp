#include "GoToController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "FileSearch.h"
#include "LanguageController.h"
#include "ReferencesController.h"

#include <CppEditor.h>
#include <ExplorerModel.h>
#include <HeaderSource.h>
#include <ProjectExplorer.h>
#include <SymbolQueries.h>

#include <cpptools/projectindex.h>

#include <newui/keyboard_constants.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <filesystem>
#include <set>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::SymbolEntry;
    using CodeToolsVsix::SymbolList;

    class GoToController::FileSymbols : public QuickPickProvider
    {
    public:
        explicit FileSymbols(GoToController& owner) : owner_(owner) {}

        std::string placeholder() const override { return "Go to a symbol in this file"; }

        void start(QuickPickModel& model) override
        {
            const unsigned question = ++owner_.question_;
            CodeToolsVsix::SymbolPlace place;
            LanguageController* language = owner_.references_->placeAtCaret(place) ? owner_.references_->languageFor(place.path) : nullptr;
            CppEditor* editor = active();
            if (language == nullptr || editor == nullptr)
            {
                model.setNote("This file's symbols aren't read (analysis is off for it, or for its language)");
                return;
            }
            path_ = editor->currentPath();
            top_ = editor->scrollTop();
            previewed_ = false;
            model.setBusy(true);
            language->outline(place, [this, question, &model](const SymbolList& list) {
                if (question != owner_.question_)
                {
                    return;
                }
                std::vector<QuickPickItem> items;
                for (const SymbolEntry& symbol : list.symbols)
                {
                    items.push_back(itemOf(symbol, false));
                }
                model.setBusy(false);
                model.setNote(list.error.empty() ? list.note : "No symbols: " + list.error);
                model.add(std::move(items));
            });
        }

        void preview(const QuickPickItem& item) override
        {
            if (CppEditor* editor = shown())
            {
                previewed_ = true;
                editor->previewLine(item.line);
            }
        }

        void picked(const QuickPickItem& item) override { owner_.openItem(item); }

        void cancelled() override
        {
            if (CppEditor* editor = previewed_ ? shown() : nullptr)
            {
                editor->setScrollTop(top_);
            }
        }

        void ended() override { ++owner_.question_; }

    private:
        CppEditor* active() const { return dynamic_cast<CppEditor*>(owner_.context_->documents->tabs().activeEditor()); }
        // The editor it started in, while its tab is the selected one.
        CppEditor* shown() const
        {
            CppEditor* editor = active();
            return editor != nullptr && editor->currentPath() == path_ ? editor : nullptr;
        }

        GoToController& owner_;
        std::wstring path_;
        float top_ = 0.0f;
        bool previewed_ = false;
    };

    class GoToController::WorkspaceSymbols : public QuickPickProvider
    {
    public:
        explicit WorkspaceSymbols(GoToController& owner) : owner_(owner) {}

        std::string placeholder() const override { return "Go to a symbol in the folder"; }

        void start(QuickPickModel& model) override
        {
            const unsigned question = ++owner_.question_;
            left_ = owner_.languages_.size();
            notes_.clear();
            model.setBusy(left_ > 0);
            for (LanguageController* language : owner_.languages_)
            {
                language->workspaceSymbols([this, question, &model](const SymbolList& list) {
                    if (question != owner_.question_)
                    {
                        return;
                    }
                    std::vector<QuickPickItem> items;
                    for (const SymbolEntry& symbol : list.symbols)
                    {
                        items.push_back(itemOf(symbol, true));
                    }
                    if (list.done)
                    {
                        --left_;
                    }
                    for (const std::string& said : { list.error, list.note })
                    {
                        if (!said.empty())
                        {
                            notes_ += (notes_.empty() ? "" : ". ") + said;
                        }
                    }
                    model.setBusy(left_ > 0);
                    model.setNote(notes_);
                    model.add(std::move(items));
                });
            }
        }

        void picked(const QuickPickItem& item) override { owner_.openItem(item); }
        void ended() override { ++owner_.question_; }

    private:
        GoToController& owner_;
        std::size_t left_ = 0;   // languages that have more to say
        std::string notes_;
    };

    class GoToController::Files : public QuickPickProvider
    {
    public:
        explicit Files(GoToController& owner) : owner_(owner) {}

        std::string placeholder() const override { return "Go to a file in the folder"; }

        void start(QuickPickModel& model) override
        {
            const unsigned question = ++owner_.question_;
            FileSearch::Query query;
            query.folder = owner_.explorer_->folder();
            if (query.folder.empty())
            {
                model.setNote("No folder is open");
                return;
            }
            query.skips = [](const std::string& name, bool folder) {
                return folder ? CodeToolsVsix::isSkippedExplorerFolder(name) : CodeToolsVsix::isSkippedExplorerFile(name);
            };
            // The files with a tab come first.
            std::set<std::string> open;
            const CodeToolsVsix::DocumentTabs& tabs = owner_.context_->documents->tabs();
            for (std::size_t i = 0; i < tabs.count(); ++i)
            {
                open.insert(FileSearch::keyOf(newui::wideToUtf8(tabs.pathAt(i))));
            }
            model.setBusy(true);
            const auto cancel = std::make_shared<std::atomic<bool>>(false);
            owner_.cancelList_ = cancel;
            GoToController* owner = &owner_;   // stops the worker before it goes
            owner_.worker_.add([owner, question, &model, query, open, cancel, loop = &newui::RunLoop::current()]() {
                std::vector<std::string> paths = FileSearch(query).list(kMaxFiles, *cancel);
                if (*cancel)
                {
                    return;
                }
                const std::filesystem::path folder = std::filesystem::u8path(query.folder);
                std::vector<QuickPickItem> items;
                items.reserve(paths.size());
                for (std::string& path : paths)
                {
                    QuickPickItem item;
                    item.file = (folder / std::filesystem::u8path(path)).u8string();
                    const std::size_t slash = path.rfind('/');
                    item.nameAt = slash == std::string::npos ? 0 : slash + 1;
                    item.kind = "file";
                    item.text = std::move(path);
                    items.push_back(std::move(item));
                }
                std::stable_partition(items.begin(), items.end(),
                                      [&open](const QuickPickItem& item) { return open.count(FileSearch::keyOf(item.file)) != 0; });
                const bool cut = items.size() >= kMaxFiles;
                loop->post(owner, [owner, question, &model, cut, items = std::move(items)]() mutable {
                    if (question == owner->question_)
                    {
                        model.setBusy(false);
                        model.setNote(cut ? "The folder has more files than are listed" : "");
                        model.add(std::move(items));
                    }
                });
            });
        }

        void picked(const QuickPickItem& item) override { owner_.openItem(item); }

        void ended() override
        {
            ++owner_.question_;
            if (owner_.cancelList_ != nullptr)
            {
                *owner_.cancelList_ = true;
            }
        }

    private:
        GoToController& owner_;
    };

    class GoToController::Commands : public QuickPickProvider
    {
    public:
        explicit Commands(GoToController& owner) : owner_(owner) {}

        std::string placeholder() const override { return "Run a command"; }

        void start(QuickPickModel& model) override
        {
            const CommandsController& commands = *owner_.context_->commands;
            std::vector<QuickPickItem> items;
            std::size_t off = 0;
            for (const std::string& id : commands.ids())
            {
                const CommandsController::Label& label = commands.label(id);
                if (label.text.empty() || id == kPaletteCommand)
                {
                    continue;
                }
                if (!commands.enabled(id))
                {
                    ++off;
                    continue;
                }
                QuickPickItem item;
                item.id = id;
                item.text = label.text;
                const std::size_t group = item.text.rfind(": ");
                item.nameAt = group == std::string::npos ? 0 : group + 2;
                item.detail = label.shortcut;
                items.push_back(std::move(item));
            }
            // The last ones run come first, then by name.
            const auto rank = [this](const QuickPickItem& item) { return std::find(recent_.begin(), recent_.end(), item.id) - recent_.begin(); };
            std::sort(items.begin(), items.end(), [&rank](const QuickPickItem& a, const QuickPickItem& b) {
                return rank(a) != rank(b) ? rank(a) < rank(b) : a.text < b.text;
            });
            model.setNote(off == 0 ? "" : std::to_string(off) + (off == 1 ? " command that can't run now isn't listed" : " commands that can't run now aren't listed"));
            model.add(std::move(items));
        }

        void picked(const QuickPickItem& item) override
        {
            recent_.erase(std::remove(recent_.begin(), recent_.end(), item.id), recent_.end());
            recent_.insert(recent_.begin(), item.id);
            if (recent_.size() > kRecentCommands)
            {
                recent_.pop_back();
            }
            if (!owner_.context_->commands->run(item.id))
            {
                owner_.context_->status(item.text + " can't run now");
            }
        }

    private:
        GoToController& owner_;
        std::vector<std::string> recent_;   // ids, the last run first
    };

    class GoToController::HeaderSource : public QuickPickProvider
    {
    public:
        explicit HeaderSource(GoToController& owner) : owner_(owner) {}
        std::string placeholder() const override { return "Switch to which file?"; }
        void start(QuickPickModel& model) override { model.add(owner_.counterparts_); }
        void picked(const QuickPickItem& item) override { owner_.openItem(item); }

    private:
        GoToController& owner_;
    };

    void GoToController::switchHeaderSource()
    {
        const std::filesystem::path path(context_->documents->tabs().activePath());
        if (path.empty())
        {
            return;
        }
        const CodeToolsVsix::ProjectExplorer* explorer = explorer_->folder().empty() ? nullptr : explorer_->explorer();
        const std::shared_ptr<const cpptools::IndexSnapshot> index = explorer != nullptr ? explorer->sharedIndex()->snapshot() : nullptr;
        FileSearch::Query query;
        query.folder = explorer_->folder();
        query.skips = [](const std::string& name, bool folder) {
            return folder ? CodeToolsVsix::isSkippedExplorerFolder(name) : CodeToolsVsix::isSkippedExplorerFile(name);
        };
        worker_.add([this, path, index, query, asked = ++switchAsked_, loop = &newui::RunLoop::current()]() {
            // What is beside it, then the folder's.
            std::vector<std::string> files;
            std::error_code ignored;
            for (std::filesystem::directory_iterator it(path.parent_path(), ignored), end; it != end; it.increment(ignored))
            {
                files.push_back(it->path().u8string());
            }
            if (!query.folder.empty())
            {
                const std::filesystem::path folder = std::filesystem::u8path(query.folder);
                const std::atomic<bool> cancel{ false };
                for (const std::string& file : FileSearch(query).list(kMaxFiles, cancel))
                {
                    files.push_back((folder / std::filesystem::u8path(file)).u8string());
                }
            }
            const CodeToolsVsix::Counterparts found = CodeToolsVsix::counterpartsOf(path.u8string(), files, index.get());
            loop->post(this, [this, path, found, asked, folder = query.folder]() {
                if (asked != switchAsked_)
                {
                    return;
                }
                counterparts_.clear();
                for (const std::string& file : found.files)
                {
                    QuickPickItem item;
                    item.kind = "file";
                    item.file = file;
                    const std::filesystem::path full = std::filesystem::u8path(file);
                    const std::filesystem::path shorter = full.lexically_relative(folder.empty() ? path.parent_path() : std::filesystem::u8path(folder));
                    item.text = (shorter.empty() ? full : shorter).generic_u8string();
                    const std::size_t slash = item.text.rfind('/');
                    item.nameAt = slash == std::string::npos ? 0 : slash + 1;
                    counterparts_.push_back(std::move(item));
                }
                if (counterparts_.empty())
                {
                    context_->status(std::string(CodeToolsVsix::isCppHeader(path.u8string()) ? "No source" : "No header") + " found for " + path.filename().u8string());
                }
                else if (found.certain)
                {
                    openItem(counterparts_.front());
                }
                else
                {
                    pick_->open(*providers_[4]);
                }
            });
        });
    }

    void GoToController::bind(IdeContext& context, QuickPickController& pick, ReferencesController& references, ExplorerController& explorer,
                              std::vector<LanguageController*> languages)
    {
        context_ = &context;
        pick_ = &pick;
        references_ = &references;
        explorer_ = &explorer;
        languages_ = std::move(languages);
        providers_.push_back(std::make_unique<FileSymbols>(*this));
        providers_.push_back(std::make_unique<WorkspaceSymbols>(*this));
        providers_.push_back(std::make_unique<Files>(*this));
        providers_.push_back(std::make_unique<Commands>(*this));
        providers_.push_back(std::make_unique<HeaderSource>(*this));
        context.commands->add({"go.headerSource", [this]() { switchHeaderSource(); }, [this]() {
            const std::string path = newui::wideToUtf8(context_->documents->tabs().activePath());
            return CodeToolsVsix::isCppHeader(path) || CodeToolsVsix::isCppSource(path);
        }, newui::vkLetterO, newui::kmAlt});
        const auto folderOpen = [this]() { return !explorer_->folder().empty(); };
        context.commands->add({"go.symbolInFile", [this]() { pick_->open(*providers_[0]); }, [this]() { return references_->activeEditor() != nullptr; },
                               newui::vkLetterO, newui::kmCtrl | newui::kmShift});
        context.commands->add({"go.symbol", [this]() { pick_->open(*providers_[1]); }, folderOpen, newui::vkLetterT, newui::kmCtrl});
        context.commands->add({kPaletteCommand, [this]() { pick_->open(*providers_[3]); }, {}, newui::vkLetterP, newui::kmCtrl | newui::kmShift});
        context.commands->add({"go.file", [this]() { pick_->open(*providers_[2]); }, folderOpen, newui::vkLetterP, newui::kmCtrl});
    }

    void GoToController::shutdown()
    {
        ++question_;
        if (cancelList_ != nullptr)
        {
            *cancelList_ = true;
        }
        worker_.stop();
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void GoToController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void GoToController::openItem(const QuickPickItem& item)
    {
        const auto* editor = dynamic_cast<const CppEditor*>(
            context_->documents->openAt(std::filesystem::u8path(item.file).make_preferred().wstring(), item.line, item.column));
        // The user goes on there: opening alone leaves the keyboard where it was.
        if (editor != nullptr && editor->textControl() != nullptr && editor->textControl()->rootView() != nullptr)
        {
            editor->textControl()->rootView()->takeKeyboard(editor->textControl());
        }
    }

    QuickPickItem GoToController::itemOf(const SymbolEntry& symbol, bool withFile)
    {
        QuickPickItem item;
        item.text = symbol.text();
        item.nameAt = symbol.prefix.size();
        item.kind = symbol.kind;
        item.file = symbol.file;
        item.line = symbol.line;
        item.column = symbol.column;
        item.detail = (withFile ? std::filesystem::u8path(symbol.file).filename().u8string() + ":" : std::string()) + std::to_string(symbol.line);
        return item;
    }
}
