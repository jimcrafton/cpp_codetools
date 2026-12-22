#include "LanguageController.h"

#include "DocumentsController.h"
#include "OutputController.h"

#include <newui/runloop.h>
#include <newui/utils.h>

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
        loop_->postDelayed(this, kPoll, [this]() {
            poll();
            return false;   // repeats
        });
    }

    void LanguageController::shutdown()
    {
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
        }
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

    void LanguageController::poll()
    {
        const std::vector<OpenDocument> documents = openDocuments();
        std::size_t hash = documents.size();
        for (const OpenDocument& document : documents)
        {
            hash = hash * 31 + std::hash<std::string>()(document.path);
            hash = hash * 31 + static_cast<std::size_t>(document.editor->editVersion());
            hash = hash * 31 + std::hash<const void*>()(document.editor);
        }
        hash = hash * 31 + pollKey();
        if (hash != pollHash_ || !synced_ || wantsSync())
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
            connectEditor(*document.editor, hooks.connections);
        }
        for (auto it = hooks_.begin(); it != hooks_.end();)
        {
            it = open.count(it->first) == 0 ? hooks_.erase(it) : std::next(it);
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

    void LanguageController::say(const std::string& message)
    {
        OutputController::append(message);
        if (context_ != nullptr && context_->status)
        {
            context_->status(message);
        }
    }

    void LanguageController::lineColumnOf(const std::wstring& text, std::size_t offset, std::size_t& line, std::size_t& column)
    {
        line = 1;
        column = 1;
        const std::size_t end = offset < text.size() ? offset : text.size();
        for (std::size_t i = 0; i < end; ++i)
        {
            if (text[i] == L'\n')
            {
                ++line;
                column = 1;
            }
            else if (text[i] < 0xDC00 || text[i] > 0xDFFF)   // a low surrogate ends a pair already counted
            {
                ++column;
            }
        }
    }
}
