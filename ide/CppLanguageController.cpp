#include "CppLanguageController.h"

#include <newui/runloop.h>
#include <newui/utils.h>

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
