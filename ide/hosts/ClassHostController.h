#pragma once

#include "../IdeContext.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <cstdint>

namespace codetools
{
    class ExplorerController;

    // The class model and class edits for MCP and Python, over the explorer's classes and DocumentsController's ClassEdits,
    // which also keep a script run's undo step.
    class ClassHostController : public newui::Controller, public scripting::ClassHost, public scripting::ScriptUndoHost
    {
    public:
        static constexpr std::size_t kMaxRelationDepth = 4;
        static constexpr std::size_t kMaxLabelChars = 40;   // of the script, in its undo step's label

        explicit ClassHostController(ExplorerController& explorer) : explorer_(explorer) {}
        void bind(IdeContext& context) { context_ = &context; }

        std::string findClasses(const std::string& filter, std::size_t limit) override;
        std::string classInfo(const std::string& name, bool inherited) override;
        std::string classRelations(const std::string& name, std::size_t depth) override;
        scripting::ClassEditResult editClasses(const std::string& request, const std::string& who) override;
        scripting::ClassChecks classChecks(unsigned long long id) override;
        scripting::DiagramEditResult editDiagram(const std::string& path, const std::string& operations) override;

        void scriptStarting(const std::string& code) override;
        void scriptEdited(const scripting::FileEdit& edit) override;
        unsigned long long scriptEditedClasses() override;

    private:
        IdeContext* context_ = nullptr;
        ExplorerController& explorer_;
        std::uint64_t run_ = 0;   // the script run's, for ClassEdits
        std::string label_;
    };
}
