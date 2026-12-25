#pragma once

#include "LanguageController.h"

namespace codetools
{
    // C++ hover, Go to Definition, completion and signature help, from each editor's own libclang parses (CppEditor::describeAt,
    // goToDefinition, completeAt, signaturesAt).
    class CppLanguageController : public LanguageController
    {
    public:
        bool handles(const CodeToolsVsix::CppEditor& editor) const override;
        bool goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path) override;

    protected:
        bool requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask) override;
        // After . -> and :: (libclang lists the members, or the scope's names).
        bool triggersCompletion(const newui::text::PieceTree& text, std::size_t caret, wchar_t typed) const override;
        std::wstring lineCommentStart() const override { return L"//"; }
        void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections) override;

    private:
        // Signature help for the call at the editor's caret, if it is in one.
        void requestSignatures(const std::string& path);
        // The caret moved while signature help is open: closes it outside its call, asks again in another argument.
        void signatureCaretMoved(const std::string& path);

        // The last completion asked of each editor (an editor's answer matches it by caret and text version).
        std::map<CodeToolsVsix::CppEditor*, CompletionAsk> asked_;
    };
}
