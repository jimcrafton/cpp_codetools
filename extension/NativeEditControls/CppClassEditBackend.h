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
        std::string memberText(const std::string& classId, const std::string& memberId, MemberText what,
                               const EditContext& context) const override;
        std::vector<EditCheck> checksFor(const MemberEditRequest& request, const EditContext& context) const override;
        bool plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                  std::string& error) const override;

        // Where a class's methods are defined: the file most of them are defined in other than its header, else the
        // .cpp beside the header (when it exists); "" for none. Paths as the model writes them.
        static std::string sourceFileOf(const classmodel::Type& type, const EditContext& context);
        // The id a new class will have once indexed (its USR): "c:@N@geo@S@Polygon", a template's "c:@N@geo@ST>1#T@Box".
        static std::string newClassId(const std::string& scope, const std::string& name, const std::string& templateParameter);
        // CL-4: how `holder`'s code names `target` (the namespaces they share left off); whether a class is a newui
        // component (owned ones are plain pointers); whether `derived` reaches `base` through its bases.
        static std::string spelledName(const classmodel::Type& holder, const classmodel::Type& target);
        static bool componentClass(const ClassSnapshot& classes, const classmodel::Type& type);
        static bool derives(const ClassSnapshot& classes, const classmodel::Type& derived, const classmodel::Type& base);

        // The compile check's flags for a file (default: cpptools::compileFlagsFor). Called on the checks' worker.
        using FlagsProvider = std::function<std::vector<std::string>(const std::string& file)>;
        void setFlagsProvider(FlagsProvider provider) { flags_ = std::move(provider); }
        // The compile check parses at most this many files: the edited ones, then the uses' files nearest the header.
        static constexpr std::size_t kMaxCompileFiles = 20;
        // A rename's compile check reads more (every file it changed, up to this many).
        static constexpr std::size_t kMaxRenameCompileFiles = 60;
        // A rename lists at most this many places in files the index doesn't read.
        static constexpr std::size_t kMaxUnindexedListed = 20;
        // A rename looks for uses references can't see in at most this many indexed files.
        static constexpr std::size_t kMaxScannedFiles = 2000;

        // Why the class body can't be edited safely: the scanner's members and nested types don't sit where the index's
        // extents say. "" when they agree, or when the index didn't read exactly `headerText` (it can't tell).
        static std::string crossCheck(const classmodel::Type& type, const std::string& header, const std::string& headerText,
                                      const classmodel::CodeIndex* index);

    private:
        bool planNewClass(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit, std::string& error) const;
        FlagsProvider flags_;
    };
}
