#pragma once

#include "LanguageController.h"

#include <build/bobanalysis.h>
#include <lex/bob_outline.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace codetools
{
    class BobService;
    class BuildController;

    // bob's front end while editing (docs/ide-bob-plan.md, B-3): BobService, given the text of
    // every open .bob / .bobi tab. Its diagnostics are squiggles in those editors, and it answers hover and Go to Definition.
    class BobLanguageController : public LanguageController
    {
    public:
        static constexpr const char* kMarkSource = "bob";   // the editors' mark layer

        static constexpr std::size_t kSymbolBatch = 500;   // of workspaceSymbols(), handed on at once

        void bind(IdeContext& context, BuildController& build, BobService& bob);

        bool handles(const CodeToolsVsix::CppEditor& editor) const override;
        bool goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path) override;

        bool handlesFile(const std::string& path) const override;
        void references(const CodeToolsVsix::SymbolPlace& place, ReferencesHandler handler) override;
        void prepareRename(const CodeToolsVsix::SymbolPlace& place, RenameStartHandler handler) override;
        void rename(const CodeToolsVsix::SymbolPlace& place, const std::string& newName, RenameHandler handler) override;
        void outline(const CodeToolsVsix::SymbolPlace& place, SymbolsHandler handler) override;
        void workspaceSymbols(SymbolsHandler handler) override;

    protected:
        bool requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask) override;
        // After a space that follows a name, a literal or a closing bracket: the receiver's selectors.
        bool triggersCompletion(const newui::text::PieceTree& text, std::size_t caret, wchar_t typed) const override;
        std::wstring lineCommentStart() const override { return L"#"; }
        void connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections) override;
        void documentsChanged(const std::vector<OpenDocument>& documents) override;
        std::size_t pollKey() const override;
        void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void linkAsked(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void stopLanguage() override;

    private:
        struct Document
        {
            std::int64_t version = 0;        // BobService's for `text`; 0: it doesn't have it yet
            std::uint64_t editVersion = 0;   // the editor's editVersion() for `text`
            std::shared_ptr<const std::string> text;   // what fixes replace
            bool shown = false;   // its editor shows marks, and Problems lists rows, from bob
        };

        // sync(), then whether bob can answer for this file; if not and `loud`, says why.
        bool ready(const std::string& path, bool loud);
        // Whether bob has exactly this text of a file, open or not; if not, `why`. Then the place's line and column.
        bool readyFor(const CodeToolsVsix::SymbolPlace& place, std::string& why, std::size_t& line, std::size_t& column);
        std::string textAsRead(const std::string& path) const;   // the text bob has of a file
        void showDiagnostics(const build::BobDiagnostics& diagnostics);
        // Asks for the document's outline; the editor takes it if its text is still the one sent.
        void requestOutline(const std::string& path);
        // Asks what the document's names are, for their colors (Settings::kSemanticHighlighting).
        void requestMeanings(const std::string& path);
        static std::vector<lex::bob::OutlineItem> toOutline(const std::vector<build::BobOutlineItem>& items);
        // The line on the tab of each document bob is stopped for.
        void showStopped();
        // Takes bob's marks out of the editor and its rows out of Problems.
        void clearShown(const std::string& path, Document& document);

        BuildController* build_ = nullptr;
        BobService* bob_ = nullptr;
        std::map<std::string, Document> documents_;   // by the tab's path (UTF-8)
    };
}
