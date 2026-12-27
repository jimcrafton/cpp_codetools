#pragma once

#include "../IdeContext.h"

#include <SymbolQueries.h>
#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace codetools
{
    class ExplorerController;
    class LanguageController;
    class ReferencesController;

    // Find References and Rename for MCP and Python: a place in a file, open or not, asked of its language as the editor
    // does. Base: newui::Controller. Owner: the root view (createOwned).
    class SymbolHostController : public newui::Controller, public scripting::SymbolHost
    {
    public:
        static constexpr std::size_t kMaxTries = 40;      // places a name without a line is looked for
        static constexpr std::size_t kMaxAnswers = 20;    // kept until asked for
        static constexpr std::size_t kMaxUses = 500;      // in one answer

        SymbolHostController(ReferencesController& references, ExplorerController& explorer) : references_(references), explorer_(explorer) {}
        void bind(IdeContext& context) { context_ = &context; }

        unsigned long long startReferences(const scripting::SymbolQuery& query) override;
        unsigned long long startRename(const scripting::SymbolQuery& query, const std::string& newName) override;
        bool symbolReady(unsigned long long id) override;
        std::string referencesFound(unsigned long long id) override;
        scripting::SymbolRenameResult applyRename(unsigned long long id, const std::string& who) override;

    private:
        struct Question
        {
            LanguageController* language = nullptr;
            CodeToolsVsix::SymbolPlace place;
            std::vector<std::size_t> offsets;   // where the name is: each tried until one is a symbol
            std::size_t next = 0;
            std::string name;                   // "" when a line and column were given
            bool renames = false;
            std::string newName;
            bool done = false;
            CodeToolsVsix::SymbolReferences found;
            CodeToolsVsix::SymbolRename rename;
        };
        unsigned long long start(const scripting::SymbolQuery& query, bool renames, const std::string& newName);
        void ask(unsigned long long id);
        // An answered question, taken out; throws HostError for one that isn't there or isn't ready.
        Question take(unsigned long long id);

        IdeContext* context_ = nullptr;
        ReferencesController& references_;
        ExplorerController& explorer_;
        std::map<unsigned long long, Question> questions_;
        unsigned long long lastId_ = 0;
    };
}
