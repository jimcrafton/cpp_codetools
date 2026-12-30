#include "BobLanguageController.h"

#include <EditorNotice.h>
#include <newui/runloop.h>
#include "BobService.h"
#include "BobSymbols.h"
#include "BuildController.h"
#include "DocumentsController.h"

#include <CppEditor.h>
#include <ProblemList.h>
#include <Settings.h>

#include <newui/utils.h>

#include <cwctype>

namespace codetools
{
    void BobLanguageController::bind(IdeContext& context, BuildController& build, BobService& bob)
    {
        LanguageController::bind(context);
        build_ = &build;
        bob_ = &bob;
        connect(bob.onChecked, [this](BobService&, const build::BobDiagnostics& diagnostics) {
            showDiagnostics(diagnostics);
            return newui::SyncReturn::Ignored;
        });
        connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string& key) {
            if (key == CodeToolsVsix::Settings::kSemanticHighlighting.key)
            {
                for (const auto& document : documents_)
                {
                    requestMeanings(document.first);   // off: the editor drops them itself
                }
            }
            return newui::SyncReturn::Ignored;
        });
        connect(bob.onStoppedChanged, [this](BobService&) {
            showStopped();
            return newui::SyncReturn::Ignored;
        });
    }

    bool BobLanguageController::handles(const CodeToolsVsix::CppEditor& editor) const
    {
        return editor.fileKind() == CodeToolsVsix::CppEditor::FileKind::Bob;
    }

    void BobLanguageController::stopLanguage()
    {
        for (auto& [path, document] : documents_)
        {
            clearShown(path, document);
        }
        documents_.clear();
    }

    std::size_t BobLanguageController::pollKey() const
    {
        return static_cast<std::size_t>(bob_->revision());
    }

    void BobLanguageController::documentsChanged(const std::vector<OpenDocument>& documents)
    {
        std::map<std::string, CodeToolsVsix::CppEditor*> open;
        for (const OpenDocument& document : documents)
        {
            if (document.editor->analyzes())   // not a large file
            {
                open[document.path] = document.editor;
            }
        }
        for (auto it = documents_.begin(); it != documents_.end();)
        {
            if (open.count(it->first) == 0)
            {
                build_->setLiveProblems(kMarkSource, std::filesystem::u8path(it->first), {});
                if (CodeToolsVsix::CppEditor* editor = editorFor(it->first))   // still open: its text grew too large
                {
                    editor->showLiveProblems(kMarkSource, {});
                    editor->setNotice("", "");
                }
                it = documents_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        std::map<std::string, std::shared_ptr<const std::string>> texts;
        std::map<std::string, bool> edited;
        for (const auto& [path, editor] : open)
        {
            Document& document = documents_[path];
            if (document.text == nullptr || document.editVersion != editor->editVersion())
            {
                document.text = std::make_shared<const std::string>(newui::utf16ToUtf8(editor->textControl()->model().text()));
                document.editVersion = editor->editVersion();
                edited[path] = true;
            }
            texts[path] = document.text;
        }
        bob_->setTabs(texts);
        for (auto& [path, document] : documents_)
        {
            const BobService::Document* known = bob_->document(path);
            const std::int64_t version = known != nullptr && *known->text == *document.text ? known->version : 0;
            if (version != 0 && version != document.version)
            {
                bob_->recheck(path);   // its problems may have come before this tab knew the version
            }
            if (version != 0 && (version != document.version || edited[path]))
            {
                requestOutline(path);
            }
            document.version = version;
        }
        showStopped();
    }

    void BobLanguageController::connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections)
    {
        connections.emplace_back(editor.onNoticeAction.add([this](CodeToolsVsix::CppEditor& shown) {
            // Not inside the button's own event: the notice goes.
            newui::RunLoop::current().post(this, [this, sender = &shown]() {
                for (const auto& document : documents_)
                {
                    if (editorFor(document.first) == sender)
                    {
                        bob_->tryAgain(document.first);
                        return;
                    }
                }
            });
            return newui::SyncReturn::Handled;
        }));
    }

    void BobLanguageController::showStopped()
    {
        for (auto& [path, document] : documents_)
        {
            CodeToolsVsix::CppEditor* editor = editorFor(path);
            if (editor == nullptr)
            {
                continue;
            }
            const std::string note = bob_->stopped(path);
            if (note.empty())
            {
                editor->setNotice("", "");
            }
            else
            {
                clearShown(path, document);
                editor->setNotice(note + ". It is analyzed again when its text changes.", "Try again");
            }
        }
    }

    bool BobLanguageController::ready(const std::string& path, bool loud)
    {
        sync();   // bob has the text as it is now
        const auto found = documents_.find(path);
        if (bob_->running() && found != documents_.end() && found->second.version != 0)
        {
            return true;
        }
        if (loud)
        {
            const std::string note = bob_->stopped(path);
            say(note.empty() ? bob_->whyNot() : note);
        }
        return false;
    }

    bool BobLanguageController::handlesFile(const std::string& path) const
    {
        const std::string extension = newui::toLowerCase(std::filesystem::u8path(path).extension().u8string());
        return extension == ".bob" || extension == ".bobi";
    }

    std::string BobLanguageController::textAsRead(const std::string& path) const
    {
        const BobService::Document* known = bob_->document(path);
        return known != nullptr ? *known->text : std::string();
    }

    bool BobLanguageController::readyFor(const CodeToolsVsix::SymbolPlace& place, std::string& why, std::size_t& line, std::size_t& column)
    {
        bob_->want();
        sync();
        bob_->refresh();
        why = bob_->stopped(place.path);
        const BobService::Document* known = bob_->document(place.path);
        if (why.empty() && !bob_->running())
        {
            why = bob_->whyNot();
        }
        else if (why.empty() && known == nullptr)
        {
            why = "bob hasn't read that file yet: try again in a moment";
        }
        else if (why.empty() && *known->text != place.text)
        {
            why = "the file changed just now: try again";
        }
        if (!why.empty())
        {
            return false;
        }
        CodeToolsVsix::SymbolUsePlace at;
        at.offset = place.offset;
        CodeToolsVsix::describeUse(at, place.text);
        line = at.line;
        column = at.column;
        return true;
    }

    void BobLanguageController::references(const CodeToolsVsix::SymbolPlace& place, ReferencesHandler handler)
    {
        std::size_t line = 0;
        std::size_t column = 0;
        CodeToolsVsix::SymbolReferences none;
        if (!readyFor(place, none.error, line, column))
        {
            handler(none);
            return;
        }
        bob_->references(place.path, line, column, [this, handler](bool ok, const build::BobReferences& found) {
            CodeToolsVsix::SymbolReferences answer;
            answer.error = "bob's front end failed on the search (see Output)";
            handler(ok ? bobsymbols::toReferences(found, [this](const std::string& path) { return textAsRead(path); }) : answer);
        });
    }

    void BobLanguageController::outline(const CodeToolsVsix::SymbolPlace& place, SymbolsHandler handler)
    {
        std::size_t line = 0;
        std::size_t column = 0;
        CodeToolsVsix::SymbolList none;
        if (!readyFor(place, none.error, line, column))
        {
            handler(none);
            return;
        }
        bob_->outline(place.path, [path = place.path, handler](bool ok, std::int64_t, const std::vector<build::BobOutlineItem>& items) {
            CodeToolsVsix::SymbolList list;
            if (!ok)
            {
                list.error = "bob's front end failed on this file (see Output)";
            }
            bobsymbols::addEntries(path, items, std::string(), list.symbols);
            handler(list);
        });
    }

    void BobLanguageController::workspaceSymbols(SymbolsHandler handler)
    {
        bob_->want();
        sync();
        bob_->refresh();
        CodeToolsVsix::SymbolList list;
        if (!bob_->running() || bob_->documents().empty())
        {
            list.note = bob_->reading() ? "The .bob files are still being read" : std::string();
            handler(list);
            return;
        }
        // Every document's outline: they answer one by one.
        struct Gathered
        {
            CodeToolsVsix::SymbolList list;
            std::size_t left = 0;
        };
        const auto gathered = std::make_shared<Gathered>();
        std::vector<std::string> paths;
        for (const auto& [key, document] : bob_->documents())
        {
            if (bob_->stopped(document.path).empty())
            {
                paths.push_back(document.path);
            }
        }
        gathered->left = paths.size();
        if (paths.empty())
        {
            handler(list);
            return;
        }
        for (const std::string& path : paths)
        {
            bob_->outline(path, [path, handler, gathered](bool ok, std::int64_t, const std::vector<build::BobOutlineItem>& items) {
                if (ok)
                {
                    bobsymbols::addEntries(path, items, std::string(), gathered->list.symbols);
                }
                --gathered->left;
                gathered->list.done = gathered->left == 0;
                if (gathered->list.done || gathered->list.symbols.size() >= kSymbolBatch)
                {
                    CodeToolsVsix::SymbolList part = std::move(gathered->list);
                    gathered->list = CodeToolsVsix::SymbolList();
                    handler(part);
                }
            });
        }
    }

    void BobLanguageController::prepareRename(const CodeToolsVsix::SymbolPlace& place, RenameStartHandler handler)
    {
        std::size_t line = 0;
        std::size_t column = 0;
        std::string why;
        if (!readyFor(place, why, line, column))
        {
            CodeToolsVsix::RenameStart none;
            none.refusal = CodeToolsVsix::RenameRefusal{ why };
            handler(none);
            return;
        }
        bob_->prepareRename(place.path, line, column, [handler](bool ok, const build::BobPrepareRename& prepared) {
            CodeToolsVsix::RenameStart failed;
            failed.refusal = CodeToolsVsix::RenameRefusal{ "bob's front end failed on the rename (see Output)" };
            handler(ok ? bobsymbols::toRenameStart(prepared) : failed);
        });
    }

    void BobLanguageController::rename(const CodeToolsVsix::SymbolPlace& place, const std::string& newName, RenameHandler handler)
    {
        // The name it has now, for the undo step's label, and any reason it can't be renamed whatever the new one.
        prepareRename(place, [this, place, newName, handler](const CodeToolsVsix::RenameStart& start) {
            CodeToolsVsix::SymbolRename refused;
            refused.oldName = start.placeholder;
            refused.newName = newName;
            refused.refusal = start.refusal;
            std::size_t line = 0;
            std::size_t column = 0;
            std::string why;
            if (!refused.refusal && !readyFor(place, why, line, column))
            {
                refused.refusal = CodeToolsVsix::RenameRefusal{ why };
            }
            if (refused.refusal)
            {
                handler(refused);
                return;
            }
            bob_->rename(place.path, line, column, newName, [this, refused, handler](bool ok, const build::BobRename& renamed) {
                if (!ok)
                {
                    CodeToolsVsix::SymbolRename failed = refused;
                    failed.refusal = CodeToolsVsix::RenameRefusal{ "bob's front end failed on the rename (see Output)" };
                    handler(failed);
                    return;
                }
                handler(bobsymbols::toRename(renamed, refused.oldName, refused.newName,
                                             [this](const std::string& path) { return textAsRead(path); }));
            });
        });
    }

    void BobLanguageController::clearShown(const std::string& path, Document& document)
    {
        if (!document.shown)
        {
            return;
        }
        if (CodeToolsVsix::CppEditor* editor = editorFor(path))
        {
            editor->showLiveProblems(kMarkSource, {});
            editor->clearServerMeanings();
        }
        build_->setLiveProblems(kMarkSource, std::filesystem::u8path(path), {});
        document.shown = false;
    }

    void BobLanguageController::showDiagnostics(const build::BobDiagnostics& diagnostics)
    {
        for (auto& [path, document] : documents_)
        {
            CodeToolsVsix::CppEditor* editor = document.version == diagnostics.version ? editorFor(path) : nullptr;
            if (editor == nullptr)
            {
                continue;   // another file (versions are never used twice), or text that has changed since
            }
            std::vector<CodeToolsVsix::BuildProblem> problems;
            std::vector<build::Diagnostic> rows;
            const std::filesystem::path file = std::filesystem::u8path(path);
            for (const build::BobProblem& problem : diagnostics.problems)
            {
                if (problem.range.line == 0 || editor->problemsHidden())
                {
                    continue;
                }
                build::Diagnostic row = build::toDiagnostic(file, problem, *document.text);
                row.tool = kMarkSource;
                rows.push_back(std::move(row));
                CodeToolsVsix::BuildProblem shown;
                shown.line = problem.range.line;
                shown.column = problem.range.column;
                shown.isError = problem.severity == "error";
                shown.message = problem.message + (problem.code.empty() ? "" : " [" + problem.code + "]");
                problems.push_back(std::move(shown));
            }
            editor->showLiveProblems(kMarkSource, problems);
            build_->setLiveProblems(kMarkSource, file, std::move(rows));
            document.shown = true;
            requestMeanings(path);   // here, as a change to what this file imports checks it again too
        }
    }

    void BobLanguageController::requestMeanings(const std::string& path)
    {
        if (!CodeToolsVsix::Settings::instance().getBool(CodeToolsVsix::Settings::kSemanticHighlighting))
        {
            return;
        }
        bob_->semanticTokens(path, [this, path](bool ok, std::int64_t version, const std::vector<build::BobToken>& tokens) {
            const auto found = documents_.find(path);
            if (!ok || found == documents_.end() || found->second.version != version || !found->second.shown)
            {
                return;   // closed, stopped, or text sent since
            }
            if (CodeToolsVsix::CppEditor* editor = editorFor(path))
            {
                editor->setServerMeanings(found->second.editVersion, bobsymbols::toSemanticTokens(tokens));
            }
        });
    }

    void BobLanguageController::requestOutline(const std::string& path)
    {
        bob_->outline(path, [this, path](bool ok, std::int64_t version, const std::vector<build::BobOutlineItem>& items) {
            const auto found = documents_.find(path);
            if (!ok || found == documents_.end() || found->second.version != version)
            {
                return;   // closed, or text sent since
            }
            if (CodeToolsVsix::CppEditor* editor = editorFor(path))
            {
                editor->setServerOutline(found->second.editVersion, toOutline(items));
            }
        });
    }

    std::vector<lex::bob::OutlineItem> BobLanguageController::toOutline(const std::vector<build::BobOutlineItem>& items)
    {
        using Kind = lex::bob::OutlineKind;
        static const std::map<std::string, Kind> kinds = {
            {"unit", Kind::Unit},         {"import", Kind::Import},   {"namespace", Kind::Namespace}, {"class", Kind::Class},
            {"protocol", Kind::Protocol}, {"record", Kind::Record},   {"enum", Kind::Enum},           {"member", Kind::Member},
            {"type", Kind::TypeAlias},    {"extends", Kind::Extends}, {"field", Kind::Field},         {"message", Kind::Message},
            {"section", Kind::Section},   {"generic", Kind::Generic}, {"requires", Kind::Requires},
        };
        std::vector<lex::bob::OutlineItem> out;
        for (const build::BobOutlineItem& item : items)
        {
            const auto kind = kinds.find(item.kind);
            if (kind == kinds.end() || item.range.line == 0)
            {
                continue;   // a kind this IDE doesn't know yet
            }
            lex::bob::OutlineItem entry;
            entry.kind = kind->second;
            entry.name = newui::utf8ToWide(item.name);
            entry.detail = newui::utf8ToWide(item.detail);
            entry.line = static_cast<std::uint32_t>((item.nameRange.line != 0 ? item.nameRange.line : item.range.line) - 1);
            entry.endLine = static_cast<std::uint32_t>(item.range.endLine != 0 ? item.range.endLine - 1 : entry.line);
            entry.children = toOutline(item.children);
            out.push_back(std::move(entry));
        }
        return out;
    }

    void BobLanguageController::pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset)
    {
        if (!ready(path, false))
        {
            return;
        }
        const std::uint64_t version = editor.editVersion();
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(editor.textControl()->model().snapshot(), offset, line, column);
        bob_->hover(path, line, column, [this, path, offset, version](bool ok, const std::optional<build::BobHover>& answer) {
            CodeToolsVsix::CppEditor* shown = ok && answer ? editorFor(path) : nullptr;
            if (shown != nullptr)
            {
                shown->showHover(offset, version, answer->text);
            }
        });
    }

    bool BobLanguageController::requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask)
    {
        if (!ready(ask.path, !ask.automatic()))
        {
            return false;
        }
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(editor.textControl()->model().snapshot(), ask.caret, line, column);
        const std::int64_t sent = documents_.at(ask.path).version;
        bob_->complete(ask.path, line, column,
                       [this, sent, ask](bool ok, std::int64_t version, const build::BobRange&, const std::string& receiver,
                                         const std::vector<build::BobCompletion>& items) {
                           if (!ok || version != sent || (ask.trigger == CompletionTrigger::Character && receiver.empty()))
                           {
                               return;   // an old text, or names in scope after a space
                           }
                           std::vector<CodeToolsVsix::CompletionItem> shown;
                           shown.reserve(items.size());
                           for (const build::BobCompletion& item : items)
                           {
                               shown.push_back(CodeToolsVsix::CompletionItem{ item.name, item.kind, item.detail });
                           }
                           completionsFound(ask, std::move(shown));
                       });
        return true;
    }

    bool BobLanguageController::triggersCompletion(const newui::text::PieceTree& text, std::size_t caret, wchar_t typed) const
    {
        if (typed != L' ' || caret < 2 || caret > text.length())
        {
            return false;
        }
        const wchar_t before = static_cast<wchar_t>(text.at(caret - 2));
        return before == L')' || before == L']' || before == L'"' || before == L'\'' || before == L'_' ||
               (std::iswalnum(before) != 0);
    }

    void BobLanguageController::linkAsked(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset)
    {
        if (!ready(path, false))
        {
            return;
        }
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(editor.textControl()->model().snapshot(), offset, line, column);
        bob_->definition(path, line, column, [this, path, offset, version = editor.editVersion()](bool ok, const std::vector<build::BobLocation>& locations) {
            CodeToolsVsix::CppEditor* shown = ok && !locations.empty() ? editorFor(path) : nullptr;
            if (shown != nullptr)
            {
                shown->showLink(offset, version);
            }
        });
    }

    bool BobLanguageController::goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path)
    {
        if (!ready(path, true))
        {
            return false;
        }
        std::size_t line = 0;
        std::size_t column = 0;
        lineColumnOf(editor.textControl()->model().snapshot(), editor.textControl()->controller().cursors().front().caret, line, column);
        bob_->definition(path, line, column, [this](bool ok, const std::vector<build::BobLocation>& locations) {
            if (!ok)
            {
                say("bob's front end failed on Go to Definition (see Output)");
                return;
            }
            CodeToolsVsix::CppEditor::DefinitionTarget target;
            if (!locations.empty())
            {
                target.path = std::filesystem::u8path(locations.front().path).make_preferred().wstring();
                target.line = locations.front().range.line;
                target.column = locations.front().range.column;
            }
            definitionFound(target);
        });
        return true;
    }
}
