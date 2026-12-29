#pragma once

#include "../FileSearch.h"
#include "../IdeContext.h"
#include "../WorkerThread.h"

#include <SymbolQueries.h>
#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace codetools
{
    class ExplorerController;
    class FindInFilesController;
    class LanguageController;
    class ReferencesController;

    // Find References, Rename, Go to Symbol and Find in Files for MCP and Python: a place in a file, open or not, asked of its
    // language as the editor does, or a search of the open folder. Base: newui::Controller. Owner: the root view (createOwned).
    class SymbolHostController : public newui::Controller, public scripting::SymbolHost
    {
    public:
        static constexpr std::size_t kMaxTries = 40;      // places a name without a line is looked for
        static constexpr std::size_t kMaxAnswers = 20;    // kept until asked for
        static constexpr std::size_t kMaxUses = 500;      // in one answer

        SymbolHostController(ReferencesController& references, ExplorerController& explorer, FindInFilesController& files,
                             std::vector<LanguageController*> languages)
            : references_(references), explorer_(explorer), files_(files), languages_(std::move(languages)) {}
        void bind(IdeContext& context) { context_ = &context; }

        unsigned long long startReferences(const scripting::SymbolQuery& query) override;
        unsigned long long startRename(const scripting::SymbolQuery& query, const std::string& newName) override;
        unsigned long long startWorkspaceSymbols(const std::string& query, std::size_t limit) override;
        unsigned long long startFileSearch(const scripting::TextSearch& search) override;
        bool symbolReady(unsigned long long id) override;
        std::string answer(unsigned long long id) override;
        scripting::SymbolRenameResult applyRename(unsigned long long id, const std::string& who) override;

    protected:
        void beforeDestruction() override;

    private:
        enum class Kind { References, Rename, Symbols, Files };
        struct Question
        {
            Kind kind = Kind::References;
            LanguageController* language = nullptr;
            CodeToolsVsix::SymbolPlace place;
            std::vector<std::size_t> offsets;   // where the name is: each tried until one is a symbol
            std::size_t next = 0;
            std::string name;                   // "" when a line and column were given
            std::string newName;
            bool done = false;
            CodeToolsVsix::SymbolReferences found;
            CodeToolsVsix::SymbolRename rename;
            // Symbols
            std::size_t limit = 0;
            std::size_t left = 0;               // languages that have more to say
            CodeToolsVsix::SymbolList symbols;
            // Files
            std::vector<FileSearch::File> files;
            FileSearch::Progress progress;
            std::uint64_t maxBytes = 0;
            std::shared_ptr<std::atomic<bool>> cancel;
        };
        unsigned long long keep(Question question);
        static std::string referencesText(const Question& question);
        static std::string symbolsText(const Question& question);
        static std::string filesText(const Question& question);
        unsigned long long start(const scripting::SymbolQuery& query, bool renames, const std::string& newName);
        void ask(unsigned long long id);
        // An answered question, taken out; throws HostError for one that isn't there or isn't ready.
        Question take(unsigned long long id);

        IdeContext* context_ = nullptr;
        ReferencesController& references_;
        ExplorerController& explorer_;
        FindInFilesController& files_;
        std::vector<LanguageController*> languages_;
        WorkerThread worker_;   // file searches
        std::map<unsigned long long, Question> questions_;
        unsigned long long lastId_ = 0;
    };
}
