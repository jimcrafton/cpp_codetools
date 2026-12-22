#pragma once

#include "LanguageController.h"

#include <build/bobserve.h>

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
        void documentsChanged(const std::vector<OpenDocument>& documents) override;
        std::size_t pollKey() const override;
        bool wantsSync() const override;
        void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void stopLanguage() override;

    private:
        struct Document
        {
            std::int64_t version = 0;
            std::size_t hash = 0;
            bool shown = false;   // its editor shows marks from the server
        };

        // Starts (or restarts, when the folder's bobc or module folders changed) the server; false when none can run.
        bool ensureServer();
        void stopServer();
        void showDiagnostics(const build::BobDiagnostics& diagnostics);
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
