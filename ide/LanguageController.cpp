#include "LanguageController.h"

#include "DocumentsController.h"
#include "OutputController.h"

#include <newui/runloop.h>
#include <newui/utils.h>

#include <cwctype>
#include <functional>
#include <set>

namespace codetools
{
    void LanguageController::bind(IdeContext& context)
    {
        context_ = &context;
        loop_ = &newui::RunLoop::current();
    }

    void LanguageController::start()
    {
        // An editor just opened is hooked at once: what is typed before the next poll asks for completion too.
        opened_ = context_->documents->onActiveSourceChanged.add([this](DocumentsController&, const std::wstring&) {
            hookEditors(openDocuments());
            return newui::SyncReturn::Ignored;
        });
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
        // A new editor at once: what is typed before the next poll must be heard too.
        connect(context_->documents->onEditorCreated, [this](DocumentsController&) {
            loop_->post(this, [this]() { sync(); });
            return newui::SyncReturn::Ignored;
        });
    }

    void LanguageController::shutdown()
    {
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
        opened_ = newui::ScopedConnection();
        hooks_.clear();
        stopLanguage();
    }

    void LanguageController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    std::vector<LanguageController::OpenDocument> LanguageController::openDocuments() const
    {
        std::vector<OpenDocument> documents;
        if (context_ == nullptr || context_->documents == nullptr)
        {
            return documents;
        }
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(tabs.editorAt(i));
            if (editor != nullptr && editor->textControl() != nullptr && handles(*editor))
            {
                documents.push_back({ newui::wideToUtf8(tabs.pathAt(i)), editor });
            }
        }
        return documents;
    }

    CodeToolsVsix::CppEditor* LanguageController::editorFor(const std::string& path) const
    {
        for (const OpenDocument& document : openDocuments())
        {
            if (document.path == path)
            {
                return document.editor;
            }
        }
        return nullptr;
    }

    std::string LanguageController::pathOf(const CodeToolsVsix::CppEditor& editor) const
    {
        for (const OpenDocument& document : openDocuments())
        {
            if (document.editor == &editor)
            {
                return document.path;
            }
        }
        return std::string();
    }

    void LanguageController::poll()
    {
        const std::vector<OpenDocument> documents = openDocuments();
        std::size_t hash = documents.size();
        for (const OpenDocument& document : documents)
        {
            hash = hash * 31 + std::hash<std::string>()(document.path);
            hash = hash * 31 + static_cast<std::size_t>(document.editor->editVersion());
            hash = hash * 31 + std::hash<const void*>()(document.editor);
            hash = hash * 31 + (document.editor->analyzes() ? 1 : 0);
        }
        hash = hash * 31 + pollKey();
        if (hash != pollHash_ || !synced_)
        {
            pollHash_ = hash;
            synced_ = true;
            hookEditors(documents);
            documentsChanged(documents);
        }
    }

    void LanguageController::sync()
    {
        poll();
    }

    void LanguageController::hookEditors(const std::vector<OpenDocument>& documents)
    {
        std::set<CodeToolsVsix::CppEditor*> open;
        for (const OpenDocument& document : documents)
        {
            open.insert(document.editor);
            auto found = hooks_.find(document.editor);
            // A new editor, or a new one where a closed one was (its connections then cleared themselves).
            if (found != hooks_.end() && found->second.path == document.path && !found->second.connections.empty() &&
                found->second.connections.front().connected())
            {
                continue;
            }
            Hooks& hooks = hooks_[document.editor];
            hooks.path = document.path;
            hooks.connections.clear();
            hooks.connections.emplace_back(document.editor->onPointerRest.add(
                [this, path = document.path](CodeToolsVsix::CppEditor&, std::size_t offset) {
                    // Not inside the editor's event; the editor is looked up again by then.
                    loop_->post(this, [this, path, offset]() {
                        if (CodeToolsVsix::CppEditor* editor = editorFor(path))
                        {
                            pointerRested(*editor, path, offset);
                        }
                    });
                    return newui::SyncReturn::Handled;
                }));
            hooks.connections.emplace_back(document.editor->onLinkAsked.add(
                [this, path = document.path](CodeToolsVsix::CppEditor&, std::size_t offset) {
                    loop_->post(this, [this, path, offset]() {
                        if (CodeToolsVsix::CppEditor* editor = editorFor(path))
                        {
                            linkAsked(*editor, path, offset);
                        }
                    });
                    return newui::SyncReturn::Handled;
                }));
            hooks.connections.emplace_back(document.editor->onLinkClicked.add(
                [this, path = document.path](CodeToolsVsix::CppEditor&) {
                    loop_->post(this, [this, path]() {
                        CodeToolsVsix::CppEditor* editor = editorFor(path);
                        if (editor != nullptr && editor->analyzes())
                        {
                            goToDefinition(*editor, path);
                        }
                    });
                    return newui::SyncReturn::Handled;
                }));
            if (document.editor->textControl() != nullptr)
            {
                hooks.connections.emplace_back(document.editor->textControl()->onCharTyped.add(
                    [this, path = document.path](newui::TextControl& text, wchar_t typed) {
                        charTyped(path, text, typed);
                        return newui::SyncReturn::Ignored;
                    }));
            }
            connectEditor(*document.editor, hooks.connections);
        }
        for (auto it = hooks_.begin(); it != hooks_.end();)
        {
            it = open.count(it->first) == 0 ? hooks_.erase(it) : std::next(it);
        }
        for (auto it = wordAsked_.begin(); it != wordAsked_.end();)
        {
            it = open.count(it->first) == 0 ? wordAsked_.erase(it) : std::next(it);
        }
    }

    void LanguageController::definitionFound(const CodeToolsVsix::CppEditor::DefinitionTarget& target)
    {
        if (target.path.empty())
        {
            say("no declaration found for the name at the caret");
            return;
        }
        context_->documents->openAt(target.path, target.line, target.column);
    }

    bool LanguageController::complete(CodeToolsVsix::CppEditor& editor, const std::string& path, CompletionTrigger trigger)
    {
        if (!editor.analyzes() || editor.textControl() == nullptr || editor.completion() == nullptr || editor.textControl()->controller().cursors().size() != 1)
        {
            return false;
        }
        CompletionAsk ask;
        ask.path = path;
        ask.caret = editor.textControl()->controller().cursors().front().caret;
        const newui::text::PieceTree text = editor.textControl()->model().snapshot();
        ask.start = CodeToolsVsix::CompletionController::wordStart(text, ask.caret);
        ask.editVersion = editor.editVersion();
        ask.typed = newui::toWideString(text.substring(ask.start, ask.caret - ask.start));
        ask.trigger = trigger;
        return requestCompletions(editor, ask);
    }

    void LanguageController::charTyped(const std::string& path, newui::TextControl& text, wchar_t typed)
    {
        if (text.controller().cursors().size() != 1)
        {
            return;
        }
        const newui::text::PieceTree all = text.model().snapshot();
        const std::size_t caret = text.controller().cursors().front().caret;
        CompletionTrigger trigger = CompletionTrigger::Character;
        if (!triggersCompletion(all, caret, typed))
        {
            // A letter in a word that starts with one and hasn't been asked about yet (so not again after Escape, or after
            // nothing fitted), outside a comment or string, with no list open.
            const bool letter = typed == L'_' || std::iswalpha(typed) != 0;
            CodeToolsVsix::CppEditor* editor = editorFor(path);
            const std::size_t start = CodeToolsVsix::CompletionController::wordStart(all, caret);
            if (!letter || editor == nullptr || editor->completion() == nullptr || editor->completion()->isOpen() || start >= caret ||
                (all.at(start) != u'_' && std::iswalpha(all.at(start)) == 0) ||
                CodeToolsVsix::CompletionController::inCommentOrString(text, caret - 1))
            {
                return;
            }
            const auto asked = wordAsked_.find(editor);
            if (asked != wordAsked_.end() && asked->second == start)
            {
                return;
            }
            wordAsked_[editor] = start;
            const std::wstring marker = lineCommentStart();
            const std::size_t from = all.lineStart(all.lineOfOffset(caret));
            if (!marker.empty() && newui::toWideString(all.substring(from, caret - from)).find(marker) != std::wstring::npos)
            {
                return;   // a comment not colored yet
            }
            trigger = CompletionTrigger::Word;
        }
        // After the edit has settled (the list closes on a trigger character first).
        loop_->post(this, [this, path, trigger]() {
            if (CodeToolsVsix::CppEditor* editor = editorFor(path))
            {
                complete(*editor, path, trigger);
            }
        });
    }

    void LanguageController::completionsFound(const CompletionAsk& ask, std::vector<CodeToolsVsix::CompletionItem> items)
    {
        CodeToolsVsix::CppEditor* editor = editorFor(ask.path);
        if (editor == nullptr || editor->completion() == nullptr || editor->textControl() == nullptr)
        {
            return;   // closed
        }
        if (editor->editVersion() != ask.editVersion)
        {
            // Typed on since: still wanted while the caret is in the same word and it still starts as it did.
            newui::TextControl& text = *editor->textControl();
            const newui::text::PieceTree now = text.model().snapshot();
            const std::size_t caret = text.controller().cursors().size() == 1 ? text.controller().cursors().front().caret : 0;
            if (caret < ask.caret || caret > now.length() || CodeToolsVsix::CompletionController::wordStart(now, caret) != ask.start ||
                newui::toWideString(now.substring(ask.start, ask.typed.size())) != ask.typed)
            {
                return;
            }
        }
        if (items.empty())
        {
            if (!ask.automatic())
            {
                say("No completions here");
            }
            return;
        }
        editor->completion()->show(ask.start, std::move(items));
    }

    void LanguageController::say(const std::string& message)
    {
        OutputController::append(message);
        if (context_ != nullptr && context_->status)
        {
            context_->status(message);
        }
    }

    std::size_t LanguageController::offsetOf(const std::wstring& text, std::size_t line, std::size_t column)
    {
        std::size_t at = 0;
        for (std::size_t l = 1; l < line; ++l)
        {
            at = text.find(L'\n', at);
            if (at == std::wstring::npos)
            {
                return std::wstring::npos;
            }
            ++at;
        }
        for (std::size_t c = 1; c < column; ++c)
        {
            if (at >= text.size() || text[at] == L'\n')
            {
                return std::wstring::npos;
            }
            const bool pair = text[at] >= 0xD800 && text[at] <= 0xDBFF && at + 1 < text.size();
            at += pair ? 2 : 1;
        }
        return at;
    }

    void LanguageController::lineColumnOf(const newui::text::PieceTree& text, std::size_t offset, std::size_t& line, std::size_t& column)
    {
        const std::size_t end = offset < text.length() ? offset : text.length();
        line = 1 + text.count(u'\n', 0, end);
        std::size_t start = end;
        while (start > 0 && text.at(start - 1) != u'\n')
        {
            --start;
        }
        column = 1;
        for (const char16_t unit : text.substring(start, end - start))
        {
            if (unit < 0xDC00 || unit > 0xDFFF)   // a low surrogate ends a pair already counted
            {
                ++column;
            }
        }
    }
}
