#include "CppLanguageController.h"

#include <newui/runloop.h>

#include <cwctype>

namespace codetools
{
    bool CppLanguageController::handles(const CodeToolsVsix::CppEditor& editor) const
    {
        return editor.fileKind() == CodeToolsVsix::CppEditor::FileKind::Cpp;
    }

    void CppLanguageController::connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections)
    {
        connections.emplace_back(editor.onDescribed.add([](CodeToolsVsix::CppEditor& sender, const CodeToolsVsix::CppEditor::Description& description) {
            sender.showHover(description.offset, description.version, description.text);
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
        connections.emplace_back(editor.onDefinitionFound.add([this](CodeToolsVsix::CppEditor&, const CodeToolsVsix::CppEditor::DefinitionTarget& target) {
            loop_->post(this, [this, target]() { definitionFound(target); });   // opening a tab: not inside the editor's event
            return newui::SyncReturn::Handled;
        }));
    }

    void CppLanguageController::pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& /*path*/, std::size_t offset)
    {
        editor.describeAt(offset);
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

    bool CppLanguageController::triggersCompletion(const std::wstring& text, std::size_t caret, wchar_t typed) const
    {
        if (caret == 0 || caret > text.size())
        {
            return false;
        }
        const wchar_t before = caret >= 2 ? text[caret - 2] : L'\0';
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
