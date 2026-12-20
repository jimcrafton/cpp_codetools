#pragma once

// The C++ member edits (docs/class-view-plan.md §5.1, §5.2, §5.5, CL-3b): planned by cpptools_codegen's member
// planners on the buffers, with checks that read the C++ index (as classmodel::CodeIndex) and the class model.

#include "ClassEditBackend.h"

namespace CodeToolsVsix
{
    // Base: ClassEditBackend (plain, not a component). Owner: ClassEdits (addBackend).
    class CppClassEditBackend : public ClassEditBackend
    {
    public:
        std::string language() const override { return "c++"; }
        std::string notEditable(const classmodel::Type& owner, const std::string& memberId) const override;
        std::vector<std::pair<std::string, std::string>> overridable(const ClassSnapshot& classes,
                                                                     const std::string& classId) const override;
        std::string commentOf(const std::string& classId, const std::string& memberId, const EditContext& context) const override;
        std::vector<EditCheck> checksFor(const MemberEditRequest& request, const EditContext& context) const override;
        bool plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                  std::string& error) const override;

        // Where a class's methods are defined: the file most of them are defined in other than its header, else the
        // .cpp beside the header (when it exists); "" for none. Paths as the model writes them.
        static std::string sourceFileOf(const classmodel::Type& type, const EditContext& context);
    };
}
