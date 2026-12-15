#pragma once

// Edits a project's CMake files (docs/ide-plan.md, "CMake project editing"): plans with cmakemodel's editor against the
// live text (an open editor's, else disk) and applies through the DocumentEditService, so an open file gets one
// undoable step and a closed one is rewritten with its BOM and line endings kept. Edit thread only.

#include "DocumentEditService.h"

#include <cmakemodel/editor.h>
#include <cmakemodel/model.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    struct CMakeEditRequest
    {
        enum class Kind
        {
            AddSource,
            RemoveSource,
            AddLink,
            RemoveLink,
        };

        Kind kind = Kind::AddSource;
        std::string target;
        std::string item;   // a source path (absolute, or relative to the source dir) or a link item; UTF-8
        cmakemodel::LinkScope scope = cmakemodel::LinkScope::Private;
    };

    struct CMakeEditOutcome
    {
        cmakemodel::EditStatus status = cmakemodel::EditStatus::Refused;
        bool applied = false;           // the edits are in the file / editor now
        std::string reason;             // why not Changed, or why applying failed; UTF-8
        std::filesystem::path file;     // the CMake file planned for
        std::uint32_t line = 0;         // 1-based: the reason's line, or the first edit's
        std::vector<cmakemodel::TextEdit> edits;
        std::wstring before;            // the text the edits are for
    };

    class CMakeEditService
    {
    public:
        explicit CMakeEditService(DocumentEditService& documents) : documents_(documents) {}

        // What would change; nothing is written.
        CMakeEditOutcome plan(const cmakemodel::Model& model, const CMakeEditRequest& request);
        // Plans and applies. A file changed between the read and the write is not touched (VersionMismatch).
        CMakeEditOutcome apply(const cmakemodel::Model& model, const CMakeEditRequest& request);

    private:
        CMakeEditOutcome run(const cmakemodel::Model& model, const CMakeEditRequest& request, bool write);

        DocumentEditService& documents_;
    };

    const char* toString(cmakemodel::EditStatus status);
}
