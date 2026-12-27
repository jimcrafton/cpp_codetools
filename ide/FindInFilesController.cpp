#include "FindInFilesController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "FindInFilesBar.h"
#include "OutputController.h"
#include "ReferencesController.h"
#include "ReferencesModel.h"

#include <CppEditor.h>
#include <ExplorerModel.h>
#include <Settings.h>

#include <newui/keyboard_constants.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    using CodeToolsVsix::CppEditor;
    using CodeToolsVsix::NativeEditor;
    using CodeToolsVsix::Settings;
    using CodeToolsVsix::SymbolRename;
    using CodeToolsVsix::SymbolUsePlace;

    namespace
    {
        std::string inQuotes(const std::string& text)
        {
            return "\"" + text + "\"";
        }

        std::uint64_t maxFileBytes()
        {
            return static_cast<std::uint64_t>(Settings::instance().getInt(Settings::kSearchMaxFileMb, 0, Settings::kMaxLargeFileMb)) * 1024 * 1024;
        }
    }

    void FindInFilesController::bind(IdeContext& context, ReferencesController& references, ExplorerController& explorer)
    {
        context_ = &context;
        references_ = &references;
        explorer_ = &explorer;
        bar_ = new FindInFilesBar();
        bar_->setVisible(false);
        references.addAbove(bar_);
        connect(bar_->onFreeing(), [this](newui::Component&) {
            bar_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(bar_->onFind, [this](FindInFilesBar&) {
            if (!cancel())   // the button is Stop while one runs
            {
                find();
            }
            return newui::SyncReturn::Handled;
        });
        connect(bar_->onReplace, [this](FindInFilesBar&, bool preview) {
            replace(preview);
            return newui::SyncReturn::Handled;
        });
        connect(bar_->onEscape, [this](FindInFilesBar&) {
            escape();
            return newui::SyncReturn::Handled;
        });
        connect(bar_->onCloseRequested, [this](FindInFilesBar&) {
            hide();
            return newui::SyncReturn::Handled;
        });
        connect(references.onEscape, [this](ReferencesController&) {
            cancel();
            return newui::SyncReturn::Handled;
        });
        connect(explorer.onFolderChanging, [this](ExplorerController&, const std::string&) {
            cancel();
            return newui::SyncReturn::Ignored;
        });
        context.commands->add({"edit.findInFiles", [this]() { show(); }, [this]() { return !explorer_->folder().empty(); }, newui::vkLetterF,
                               newui::kmCtrl | newui::kmShift});
    }

    void FindInFilesController::shutdown()
    {
        if (running_ != nullptr)
        {
            *running_ = true;
            running_.reset();
        }
        worker_.stop();
        if (context_ != nullptr)
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void FindInFilesController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void FindInFilesController::show()
    {
        if (bar_ == nullptr)
        {
            return;
        }
        if (const auto* editor = dynamic_cast<const CppEditor*>(context_->documents->tabs().activeEditor());
            editor != nullptr && editor->textControl() != nullptr && editor->textControl()->isFocused())
        {
            const auto& ranges = editor->textControl()->selection().ranges();
            const std::size_t length = ranges.empty() ? 0 : ranges.front().length();
            if (length > 0 && length <= kMaxSeed)
            {
                const newui::text::PieceTree text = editor->textControl()->model().snapshot();
                const std::string seed = newui::utf16ToUtf8(text.substring(ranges.front().start(), length));
                if (seed.find_first_of("\r\n") == std::string::npos)
                {
                    bar_->setText(seed);
                }
            }
        }
        bar_->setVisible(true);
        references_->showPanel();
        bar_->parent()->updateLayout();
        bar_->takeFocus();
    }

    void FindInFilesController::hide()
    {
        cancel();
        if (bar_ == nullptr)
        {
            return;
        }
        newui::View* body = bar_->parent();
        if (newui::RootView* root = bar_->rootView())
        {
            root->setFocusedSubView(nullptr);   // it may be in the box
        }
        bar_->setVisible(false);
        body->updateLayout();
        if (auto* editor = dynamic_cast<CppEditor*>(context_->documents->tabs().activeEditor()); editor != nullptr && editor->textControl() != nullptr)
        {
            if (newui::RootView* root = editor->textControl()->rootView())
            {
                root->takeKeyboard(editor->textControl());
            }
        }
    }

    void FindInFilesController::escape()
    {
        if (!cancel())
        {
            hide();
        }
    }

    bool FindInFilesController::cancel()
    {
        if (running_ == nullptr)
        {
            return false;
        }
        *running_ = true;   // its last answer says it was stopped
        running_.reset();
        if (bar_ != nullptr)
        {
            bar_->setRunning(false);
        }
        return true;
    }

    SymbolUsePlace FindInFilesController::useOf(const std::string& path, const FileSearch::Match& match)
    {
        SymbolUsePlace use;
        use.file = path;
        use.line = match.line;
        use.column = match.column;
        use.offset = match.offset;
        use.length = match.length;
        use.kind = CodeToolsVsix::UseKind::Match;
        use.lineText = match.lineText;
        if (match.markLength > 0)
        {
            use.marks.push_back({ match.markAt, match.markLength });
        }
        return use;
    }

    FileSearch::Query FindInFilesController::query(const TextMatcher::Options& what, const std::string& globs, bool forReplace) const
    {
        FileSearch::Query query;
        query.folder = explorer_->folder();
        query.what = what;
        query.globs = globs;
        query.keepTexts = forReplace;
        query.maxBytes = maxFileBytes();
        query.skips = [](const std::string& name, bool folder) {
            return folder ? CodeToolsVsix::isSkippedExplorerFolder(name) : CodeToolsVsix::isSkippedExplorerFile(name);
        };
        // A document that isn't plain text (a design) has a text of its own only once it was edited.
        const auto add = [&query, forReplace](const NativeEditor* editor, const std::wstring& path) {
            std::wstring text;
            if (editor != nullptr && !path.empty() && (forReplace || editor->isDirty() || dynamic_cast<const CppEditor*>(editor) != nullptr) &&
                editor->documentText(text))
            {
                const std::string name = newui::wideToUtf8(path);
                query.open[FileSearch::keyOf(name)] = { name, std::make_shared<const std::string>(newui::wideToUtf8(text)) };
            }
        };
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            add(tabs.editorAt(i), tabs.pathAt(i));
        }
        for (std::size_t i = 0; i < tabs.hiddenCount(); ++i)
        {
            add(tabs.hiddenEditorAt(i), tabs.hiddenPathAt(i));
        }
        return query;
    }

    bool FindInFilesController::asked(TextMatcher::Options& what, TextMatcher& matcher)
    {
        what = bar_->what();
        std::string error;
        const bool good = matcher.set(what, error);
        bar_->setHint(error, !good);
        return good;
    }

    std::string FindInFilesController::scopeOf(const FileSearch::Progress& progress, std::uint64_t maxBytes)
    {
        if (!progress.error.empty())
        {
            return "Not searched: " + progress.error;
        }
        std::string text = std::to_string(progress.searched) + (progress.searched == 1 ? " file searched" : " files searched");
        if (const std::string skipped = progress.skipped(maxBytes); !skipped.empty())
        {
            text += "; skipped: " + skipped;
        }
        if (progress.cut)
        {
            text += "; there are more matches than are listed";
        }
        if (progress.cancelled)
        {
            text += "; stopped";
        }
        return text;
    }

    void FindInFilesController::find()
    {
        TextMatcher::Options what;
        TextMatcher matcher;
        if (bar_ == nullptr || !asked(what, matcher))
        {
            return;
        }
        cancel();
        ReferencesModel::Search listed;
        listed.found.name = inQuotes(what.text);
        listed.ofText = true;
        listed.running = true;
        listed.scope = "Searching...";
        const std::uint64_t id = references_->model().add(std::move(listed));
        const auto stop = std::make_shared<std::atomic<bool>>(false);
        running_ = stop;
        bar_->setRunning(true);
        const FileSearch search(query(what, bar_->globs(), false));
        const std::uint64_t maxBytes = maxFileBytes();
        worker_.add([this, id, stop, search, maxBytes, loop = &newui::RunLoop::current()]() {
            const FileSearch::Progress done = search.run(*stop, [&](std::vector<FileSearch::File> found, const FileSearch::Progress& progress) {
                std::vector<SymbolUsePlace> uses;
                for (const FileSearch::File& file : found)
                {
                    for (const FileSearch::Match& match : file.matches)
                    {
                        uses.push_back(useOf(file.path, match));
                    }
                }
                loop->post(this, [this, id, uses = std::move(uses), scope = scopeOf(progress, maxBytes)]() mutable {
                    references_->model().append(id, std::move(uses), scope);
                });
            });
            loop->post(this, [this, id, stop, scope = scopeOf(done, maxBytes)]() {
                references_->model().finish(id, scope);
                if (running_ == stop)
                {
                    running_.reset();
                    if (bar_ != nullptr)
                    {
                        bar_->setRunning(false);
                    }
                    context_->status(references_->model().summary());
                }
            });
        });
    }

    void FindInFilesController::replace(bool preview)
    {
        TextMatcher::Options what;
        TextMatcher matcher;
        if (bar_ == nullptr || !asked(what, matcher))
        {
            return;
        }
        cancel();
        const auto stop = std::make_shared<std::atomic<bool>>(false);
        running_ = stop;
        bar_->setRunning(true);
        bar_->setHint("Finding what to replace...", false);
        // A search of its own: files may have changed since the last, and it keeps the texts the edits are into.
        worker_.add([this, stop, preview, matcher, text = what.text, with = bar_->replacement(), search = FileSearch(query(what, bar_->globs(), true)),
                     loop = &newui::RunLoop::current()]() {
            SymbolRename change;
            change.ofText = true;
            change.oldName = inQuotes(text);
            change.newName = inQuotes(with);
            change.edit.label = "Replace " + change.oldName + " with " + change.newName;
            const FileSearch::Progress done = search.run(*stop, [&](std::vector<FileSearch::File> found, const FileSearch::Progress&) {
                for (const FileSearch::File& file : found)
                {
                    CodeToolsVsix::ClassEditFile edits;
                    edits.path = std::filesystem::u8path(file.path).make_preferred().wstring();
                    for (const FileSearch::Match& match : file.matches)
                    {
                        const std::string now = file.text->substr(match.offset, match.length);
                        const std::string then = matcher.replacement(*file.text, { match.offset, match.length }, with);
                        if (now == then)
                        {
                            continue;
                        }
                        edits.edits.push_back({ match.offset, match.length, then });
                        change.changes.push_back(useOf(file.path, match));
                        change.changes.back().note = "becomes " + then;
                    }
                    if (!edits.edits.empty())
                    {
                        change.edit.files.push_back(std::move(edits));
                        change.texts[file.path] = *file.text;
                    }
                }
            });
            loop->post(this, [this, stop, preview, done, change = std::move(change)]() {
                if (running_ == stop)
                {
                    running_.reset();
                    if (bar_ != nullptr)
                    {
                        bar_->setRunning(false);
                    }
                    replaced(change, done, preview);
                }
            });
        });
    }

    void FindInFilesController::replaced(SymbolRename change, const FileSearch::Progress& progress, bool preview)
    {
        const auto say = [this](const std::string& text, bool error) {
            if (bar_ != nullptr)
            {
                bar_->setHint(text, error);
            }
            OutputController::append(text);
        };
        if (!progress.error.empty() || progress.cut || change.changes.empty())
        {
            say("Nothing replaced: " + (!progress.error.empty() ? progress.error
                                        : progress.cut          ? std::string("too many matches for one step: narrow the text or the files")
                                                                : std::string("no matches")),
                !progress.error.empty() || progress.cut);
            return;
        }
        if (const std::string skipped = progress.skipped(maxFileBytes()); !skipped.empty())
        {
            change.notes.push_back("not searched: " + skipped);
        }
        if (preview)
        {
            ReferencesModel::Search search;
            search.found = change.preview();
            search.rename = std::move(change);
            references_->model().add(std::move(search));
            say("Listed, nothing changed yet: \"Replace all\" above the list makes the changes", false);
            return;
        }
        std::string error;
        if (!references_->apply(change, error))
        {
            say("Nothing replaced: " + error, true);
            return;
        }
        const std::size_t files = change.edit.files.size();
        say(std::to_string(change.changes.size()) + " replaced in " + std::to_string(files) + (files == 1 ? " file" : " files") +
                ", not saved yet. Undo Last Class Edit takes it back",
            false);
    }
}
