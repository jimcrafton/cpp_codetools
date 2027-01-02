#include "CppLanguageController.h"

#include "BuildController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"

#include <CppDiagnostics.h>
#include <ProjectExplorer.h>
#include <WorkspaceInfo.h>

#include <cpptools/quarantine.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <cwctype>
#include <exception>
#include <filesystem>

namespace codetools
{
    void CppLanguageController::bind(IdeContext& context, ExplorerController& explorer, BuildController& build)
    {
        LanguageController::bind(context);
        explorer_ = &explorer;
        build_ = &build;
        connect(build.onCompileCommandsChanged, [this](BuildController&) {
            for (const OpenDocument& document : openDocuments())
            {
                document.editor->analyzeAgain();
            }
            return newui::SyncReturn::Handled;
        });
    }

    void CppLanguageController::documentsChanged(const std::vector<OpenDocument>& documents)
    {
        for (auto it = listed_.begin(); it != listed_.end();)
        {
            const bool open = std::any_of(documents.begin(), documents.end(), [&it](const OpenDocument& d) { return d.path == *it; });
            if (!open)
            {
                build_->setLiveProblems(kProblemSource, std::filesystem::u8path(*it), {});
            }
            it = open ? std::next(it) : listed_.erase(it);
        }
        showStopped(documents);
    }

    std::size_t CppLanguageController::pollKey() const
    {
        return static_cast<std::size_t>(cpptools::Quarantine::instance().revision());
    }

    void CppLanguageController::showStopped(const std::vector<OpenDocument>& documents)
    {
        const auto keyOf = [](const std::string& path) { return newui::toLowerCase(newui::normalizePath(path)); };
        const std::string folder = explorer_->folder().empty() ? std::string() : keyOf(explorer_->folder()) + "/";
        std::set<std::string> open;
        for (const OpenDocument& document : documents)
        {
            open.insert(keyOf(document.path));
        }
        std::map<std::string, std::string> now;
        for (const cpptools::Quarantine::Stopped& file : cpptools::Quarantine::instance().stopped())
        {
            const std::string key = keyOf(file.path);
            if (open.count(key) != 0 || (!folder.empty() && key.rfind(folder, 0) == 0))   // not another folder's
            {
                now[key] = file.path;
            }
        }
        for (const auto& [key, path] : stopped_)
        {
            if (now.count(key) == 0)
            {
                build_->setLiveProblems(kStoppedSource, std::filesystem::u8path(path), {});
            }
        }
        for (const auto& [key, path] : now)
        {
            if (stopped_.count(key) != 0)
            {
                continue;
            }
            build::Diagnostic row;
            row.severity = build::Severity::Warning;   // Problems doesn't list notes
            row.file = std::filesystem::u8path(path);
            row.line = 1;
            row.column = 1;
            row.code = "clang.stopped";
            row.message = kStoppedNote;
            row.tool = kStoppedSource;
            build_->setLiveProblems(kStoppedSource, row.file, {row});
        }
        for (const OpenDocument& document : documents)
        {
            const bool stopped = now.count(keyOf(document.path)) != 0;
            if (stopped)
            {
                document.editor->setNotice(std::string(kStoppedNote) + ". It is analyzed again when its text changes.", "Try again");
                noticed_.insert(document.path);
            }
            else if (noticed_.erase(document.path) != 0)
            {
                document.editor->setNotice("", "");
            }
        }
        stopped_ = std::move(now);
    }

    void CppLanguageController::tryAgain(const std::string& path)
    {
        if (!cpptools::Quarantine::instance().isStopped(path))
        {
            return;
        }
        cpptools::Quarantine::instance().release(path);
        if (CodeToolsVsix::CppEditor* editor = editorFor(path))
        {
            editor->analyzeAgain();
        }
        if (CodeToolsVsix::ProjectExplorer* explorer = explorer_->explorer())
        {
            explorer->readAgain(path);   // the index left it out too
        }
        sync();
    }

    void CppLanguageController::showProblems(const std::string& path, const CodeToolsVsix::CppEditor& editor)
    {
        const std::filesystem::path file = std::filesystem::u8path(path);
        std::vector<build::Diagnostic> rows;
        for (const CodeToolsVsix::CppProblem& problem : editor.cppProblems())
        {
            build::Diagnostic row;
            row.severity = problem.isError ? build::Severity::Error : build::Severity::Warning;
            row.file = file;
            row.line = static_cast<std::uint32_t>(problem.line);
            row.column = static_cast<std::uint32_t>(problem.column);
            row.code = problem.option;
            row.message = problem.message;
            row.tool = kProblemSource;
            for (const CodeToolsVsix::CppFix& fix : problem.fixes)
            {
                build::FixIt out;
                out.replace = fix.replace;
                out.with = fix.with;
                out.context = fix.context;
                out.line = static_cast<std::uint32_t>(fix.line);
                out.column = static_cast<std::uint32_t>(fix.column);
                out.endLine = static_cast<std::uint32_t>(fix.endLine);
                out.endColumn = static_cast<std::uint32_t>(fix.endColumn);
                row.fixes.push_back(std::move(out));
            }
            rows.push_back(std::move(row));
        }
        rows.empty() ? listed_.erase(path) : listed_.insert(path).second;
        build_->setLiveProblems(kProblemSource, file, std::move(rows));
    }

    bool CppLanguageController::handlesFile(const std::string& path) const
    {
        return CodeToolsVsix::CppEditor::fileKindFor(std::filesystem::u8path(path).wstring()) == CodeToolsVsix::CppEditor::FileKind::Cpp;
    }

    void CppLanguageController::stopLanguage()
    {
        cancel_->store(true);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            jobs_.clear();
        }
        wake_.notify_all();
        if (worker_.joinable())
        {
            worker_.join();   // what it posted meanwhile must not run
            loop_->cancelPosts(this);
        }
    }

    void CppLanguageController::work()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (true)
        {
            wake_.wait(lock, [this]() { return stopping_ || !jobs_.empty(); });
            if (stopping_)
            {
                return;
            }
            const std::function<void()> job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();
            job();
            lock.lock();
        }
    }

    void CppLanguageController::ask(const CodeToolsVsix::SymbolPlace& place, SymbolJob job)
    {
        sync();
        CodeToolsVsix::CppSymbolQueries::Context context;
        if (const CodeToolsVsix::ProjectExplorer* explorer = explorer_->explorer(); explorer != nullptr && !explorer_->folder().empty())
        {
            context.index = explorer->sharedIndex();
            context.folder = explorer->rootPath();
            context.indexing = explorer->isLoading();
            context.unindexed = [index = context.index, folder = context.folder]() {
                return CodeToolsVsix::ProjectExplorer::unindexedFilesIn(folder, *index, kMaxUnindexedFiles);
            };
        }
        context.flags = [](const std::string& file) { return CodeToolsVsix::WorkspaceInfo::instance().compileFlagsFor(file).args; };
        context.cancel = cancel_;
        // The unsaved texts the workspace knows (hidden buffers too), and each tab's as it is this moment.
        context.buffers = CodeToolsVsix::WorkspaceInfo::instance().unsavedTexts();
        std::shared_ptr<CodeToolsVsix::CppDocument> document;
        for (const OpenDocument& open : openDocuments())
        {
            const std::string key = cpptools::ProjectIndex::normalizePath(open.path);
            for (auto it = context.buffers.begin(); it != context.buffers.end();)
            {
                it = newui::toLowerCase(cpptools::ProjectIndex::normalizePath(it->first)) == newui::toLowerCase(key) ? context.buffers.erase(it)
                                                                                                                     : std::next(it);
            }
            if (open.editor->isDirty())
            {
                context.buffers[key] = std::make_shared<const std::string>(newui::utf16ToUtf8(open.editor->textControl()->model().text()));
            }
            if (open.editor->analyzes() && newui::toLowerCase(key) == newui::toLowerCase(cpptools::ProjectIndex::normalizePath(place.path)))
            {
                document = open.editor->cppDocument();
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
            {
                return;
            }
            jobs_.push_back([this, context, document, job]() mutable {
                if (document != nullptr)
                {
                    context.session = &document->session();   // kept by `document`
                    context.sessionPath = document->path();
                    context.sessionFlags = document->flags().args;
                }
                CodeToolsVsix::CppSymbolQueries queries(context);
                if (std::function<void()> answer = job(queries); answer && !cancel_->load())
                {
                    loop_->post(this, std::move(answer));
                }
            });
        }
        if (!worker_.joinable())
        {
            worker_ = std::thread([this]() { work(); });
        }
        wake_.notify_one();
    }

    void CppLanguageController::references(const CodeToolsVsix::SymbolPlace& place, ReferencesHandler handler)
    {
        ask(place, [place, handler](CodeToolsVsix::CppSymbolQueries& queries) -> std::function<void()> {
            CodeToolsVsix::SymbolReferences found;
            try
            {
                found = queries.references(place);
            }
            catch (const std::exception& e)
            {
                found = CodeToolsVsix::SymbolReferences();
                found.error = std::string("the search failed: ") + e.what();
            }
            return [handler, found]() { handler(found); };
        });
    }

    void CppLanguageController::outline(const CodeToolsVsix::SymbolPlace& place, SymbolsHandler handler)
    {
        ask(place, [place, handler](CodeToolsVsix::CppSymbolQueries& queries) -> std::function<void()> {
            CodeToolsVsix::SymbolList list;
            try
            {
                list = queries.outline(place);
            }
            catch (const std::exception& e)
            {
                list.error = std::string("the file couldn't be read: ") + e.what();
            }
            return [handler, list = std::move(list)]() { handler(list); };
        });
    }

    void CppLanguageController::workspaceSymbols(SymbolsHandler handler)
    {
        ask(CodeToolsVsix::SymbolPlace(), [handler](CodeToolsVsix::CppSymbolQueries& queries) -> std::function<void()> {
            return [handler, list = queries.everySymbol()]() { handler(list); };
        });
    }

    void CppLanguageController::prepareRename(const CodeToolsVsix::SymbolPlace& place, RenameStartHandler handler)
    {
        ask(place, [place, handler](CodeToolsVsix::CppSymbolQueries& queries) -> std::function<void()> {
            CodeToolsVsix::RenameStart start;
            try
            {
                start = queries.prepareRename(place);
            }
            catch (const std::exception& e)
            {
                start.refusal = CodeToolsVsix::RenameRefusal{ std::string("the rename failed: ") + e.what() };
            }
            return [handler, start]() { handler(start); };
        });
    }

    void CppLanguageController::rename(const CodeToolsVsix::SymbolPlace& place, const std::string& newName, RenameHandler handler)
    {
        ask(place, [place, newName, handler](CodeToolsVsix::CppSymbolQueries& queries) -> std::function<void()> {
            CodeToolsVsix::SymbolRename renamed;
            try
            {
                renamed = queries.rename(place, newName);
            }
            catch (const std::exception& e)
            {
                renamed = CodeToolsVsix::SymbolRename();
                renamed.refusal = CodeToolsVsix::RenameRefusal{ std::string("the rename failed: ") + e.what() };
            }
            return [handler, renamed]() { handler(renamed); };
        });
    }

    bool CppLanguageController::handles(const CodeToolsVsix::CppEditor& editor) const
    {
        return editor.fileKind() == CodeToolsVsix::CppEditor::FileKind::Cpp;
    }

    void CppLanguageController::connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections)
    {
        connections.emplace_back(editor.onDescribed.add([this](CodeToolsVsix::CppEditor& sender, const CodeToolsVsix::CppEditor::Description& description) {
            std::string more;
            if (!description.usr.empty())
            {
                onDescribing.syncCallFirst(*this, description.usr, more);
            }
            sender.showHover(description.offset, description.version, description.text + (more.empty() ? "" : "\n" + more));
            return newui::SyncReturn::Handled;
        }));
        connections.emplace_back(editor.onCompleted.add([this](CodeToolsVsix::CppEditor& sender, const CodeToolsVsix::CppEditor::Completions& answer) {
            // Only the latest request's answer is shown.
            const auto asked = asked_.find(&sender);
            if (asked == asked_.end() || asked->second.caret != answer.offset || asked->second.editVersion != answer.version)
            {
                return newui::SyncReturn::Handled;
            }
            const CompletionAsk ask = asked->second;
            asked_.erase(asked);
            completionsFound(ask, answer.items);
            return newui::SyncReturn::Handled;
        }));
        connections.emplace_back(editor.onSignatures.add([](CodeToolsVsix::CppEditor& sender, const CodeToolsVsix::CppEditor::Signatures& answer) {
            // Still wanted while the caret is in the same argument of the same call.
            const std::vector<newui::text::TextCursor>& cursors = sender.textControl()->controller().cursors();
            const CodeToolsVsix::CallSite now = cursors.size() == 1
                ? CodeToolsVsix::enclosingCall(sender.textControl()->model().snapshot(), cursors.front().caret) : CodeToolsVsix::CallSite{};
            if (sender.completion() != nullptr && now.found && now.open == answer.call.open && now.argument == answer.call.argument)
            {
                sender.completion()->showSignatures(answer.call.open, answer.call.argument, answer.items);
            }
            return newui::SyncReturn::Handled;
        }));
        const std::string path = pathOf(editor);
        connections.emplace_back(editor.onCppProblems.add([this, path](CodeToolsVsix::CppEditor& sender) {
            showProblems(path, sender);
            return newui::SyncReturn::Handled;
        }));
        showProblems(path, editor);   // found before this was connected
        connections.emplace_back(editor.onNoticeAction.add([this, path](CodeToolsVsix::CppEditor&) {
            loop_->post(this, [this, path]() { tryAgain(path); });   // not inside the button's own event: the notice goes
            return newui::SyncReturn::Handled;
        }));
        connections.emplace_back(editor.textControl()->onCharTyped.add([this, path, completion = editor.completion()](newui::TextControl&, wchar_t typed) {
            // (A comma in the call shown already: signatureCaretMoved() asks.)
            if (typed == L'(' || (typed == L',' && !completion->signaturesOpen()))
            {
                loop_->post(this, [this, path]() { requestSignatures(path); });   // after the edit has settled
            }
            return newui::SyncReturn::Ignored;
        }));
        connections.emplace_back(editor.completion()->onSignatureCaretMoved.add([this, path](CodeToolsVsix::CompletionController&) {
            signatureCaretMoved(path);
            return newui::SyncReturn::Handled;
        }));
        connections.emplace_back(editor.onDefinitionFound.add([this](CodeToolsVsix::CppEditor&, const CodeToolsVsix::CppEditor::DefinitionTarget& target) {
            loop_->post(this, [this, target]() { definitionFound(target); });   // opening a tab: not inside the editor's event
            return newui::SyncReturn::Handled;
        }));
    }

    void CppLanguageController::requestSignatures(const std::string& path)
    {
        CodeToolsVsix::CppEditor* editor = editorFor(path);
        if (editor != nullptr && editor->textControl()->controller().cursors().size() == 1)
        {
            editor->signaturesAt(editor->textControl()->controller().cursors().front().caret);
        }
    }

    void CppLanguageController::signatureCaretMoved(const std::string& path)
    {
        CodeToolsVsix::CppEditor* editor = editorFor(path);
        if (editor == nullptr || editor->completion() == nullptr)
        {
            return;
        }
        CodeToolsVsix::CompletionController& shown = *editor->completion();
        const std::vector<newui::text::TextCursor>& cursors = editor->textControl()->controller().cursors();
        const CodeToolsVsix::CallSite call = cursors.size() == 1
            ? CodeToolsVsix::enclosingCall(editor->textControl()->model().snapshot(), cursors.front().caret) : CodeToolsVsix::CallSite{};
        if (!call.found || call.open != shown.signatureOpen())
        {
            shown.closeSignatures();
        }
        else if (call.argument != shown.signatureArgument())
        {
            requestSignatures(path);
        }
    }

    void CppLanguageController::pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& /*path*/, std::size_t offset)
    {
        editor.describeAt(offset);
    }

    void CppLanguageController::linkAsked(CodeToolsVsix::CppEditor& editor, const std::string& /*path*/, std::size_t offset)
    {
        editor.findLink(offset);
    }

    bool CppLanguageController::requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask)
    {
        sync();   // its events are connected
        if (!editor.completeAt(ask.caret))
        {
            return false;
        }
        asked_[&editor] = ask;
        return true;
    }

    bool CppLanguageController::triggersCompletion(const newui::text::PieceTree& text, std::size_t caret, wchar_t typed) const
    {
        if (caret == 0 || caret > text.length())
        {
            return false;
        }
        const wchar_t before = caret >= 2 ? static_cast<wchar_t>(text.at(caret - 2)) : L'\0';
        if (typed == L'.')
        {
            return caret < 2 || std::iswdigit(before) == 0;   // not in a number: 1.5
        }
        return (typed == L'>' && before == L'-') || (typed == L':' && before == L':');
    }

    bool CppLanguageController::goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& /*path*/)
    {
        sync();   // its events are connected
        return editor.goToDefinition();
    }
}
