#pragma once

#include "LanguageController.h"

#include <build/bobserve.h>
#include <lex/bob_outline.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace codetools
{
    class BuildController;

    // bob's front end while editing (docs/ide-bob-plan.md, B-3): one `bobc --serve` for the folder, fed the text of every
    // open .bob / .bobi tab. Its diagnostics are squiggles in those editors, and it answers hover and Go to Definition.
    class BobLanguageController : public LanguageController
    {
    public:
        static constexpr const char* kMarkSource = "bobc --serve";   // the editors' mark layer

        void bind(IdeContext& context, BuildController& build);
        bool serving() const;

        bool handles(const CodeToolsVsix::CppEditor& editor) const override;
        bool goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path) override;

    protected:
        bool requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask) override;
        // After a space that follows a name, a literal or a closing bracket: the receiver's selectors.
        bool triggersCompletion(const std::wstring& text, std::size_t caret, wchar_t typed) const override;
        std::wstring lineCommentStart() const override { return L"#"; }
        void documentsChanged(const std::vector<OpenDocument>& documents) override;
        std::size_t pollKey() const override;
        bool wantsSync() const override;
        void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void stopLanguage() override;

    private:
        struct Document
        {
            std::int64_t version = 0;
            std::uint64_t editVersion = 0;   // the editor's editVersion() for the text sent as `version`
            std::size_t hash = 0;
            std::string text;     // as sent with `version` (what fixes replace)
            bool shown = false;   // its editor shows marks, and Problems lists rows, from the server
        };

        // Starts (or restarts, when the folder's bobc or module folders changed) the server; false when none can run.
        bool ensureServer();
        void stopServer();
        void showDiagnostics(const build::BobDiagnostics& diagnostics);
        // Asks for the document's outline; the editor takes it if its text is still the one sent.
        void requestOutline(const std::string& path);
        static std::vector<lex::bob::OutlineItem> toOutline(const std::vector<build::BobOutlineItem>& items);
        // Takes the server's marks out of the editor and its rows out of Problems.
        void clearShown(const std::string& path, Document& document);
        void clearMarks();
        // The options for a document that is a uefi or freestanding target's main file (null: the server's).
        bool optionsFor(const std::string& path, build::BobServeOptions& out) const;

        BuildController* build_ = nullptr;
        // Not a component: a child process and its reader thread.
        std::unique_ptr<build::BobServer> server_;
        std::string serverKey_;   // bobc and options it was started with
        std::string failedKey_;   // started with these and ended or failed: not again until they change
        build::BobServeOptions serverOptions_;
        std::map<std::string, Document> documents_;   // by path (UTF-8, as sent)
        std::uint64_t markRun_ = 0;   // each showBuildProblems() call replaces the layer: a new run every time
    };
}
