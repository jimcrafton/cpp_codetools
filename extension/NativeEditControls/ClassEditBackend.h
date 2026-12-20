#pragma once

// Member edits by language (docs/class-view-plan.md §5.1, §7, CL-3b). A view asks for an edit in the model's terms
// (ids, access levels); the back end for the type's language plans it into a ClassEdit (the files' new text, the label,
// the checks to run) and says what a member offers. The views never call a language's planners themselves. C++ is
// CppClassEditBackend; bob's (CL-6) plans through bobc and takes its checks from bobc.

#include "ClassEdits.h"

#include <classmodel/classmodel.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    struct ClassSnapshot;

    // An edit a view asks for.
    struct MemberEditRequest
    {
        enum class Op
        {
            Access,        // memberId to `access`; moveField: a field moves instead of keeping its place
            Move,          // memberId next to anchorId (before, or `after`), in its band
            Toggle,        // a method's `toggle` turned `on`
            Initializer,   // a field's default initializer: `text` ("" removes it)
            DocComment,    // the comment above a member: `text` ("" removes it)
            AddField,      // `text` ("int count_ = 0") in `access`
            AddMethod,     // `text` ("void draw(Canvas& canvas) const") in `access`, with an empty definition
            Delete,        // memberId, declaration and definition
            Implement,     // memberId, or every declared-but-undefined method when memberId is ""
            Override,      // baseMethodIds (methods of the bases), in classId
        };
        enum class Toggle { Virtual, Const, Static, Override, Pure };

        Op op = Op::Access;
        std::string classId;
        std::string memberId;
        classmodel::Access access = classmodel::Access::Public;
        bool moveField = false;
        std::string anchorId;
        bool after = false;
        Toggle toggle = Toggle::Const;
        bool on = true;
        std::string text;
        std::vector<std::string> baseMethodIds;
    };

    // What planning reads: the class model, and a file's text as an edit would see it (its open buffer, else the disk).
    struct EditContext
    {
        std::shared_ptr<const classmodel::CodeIndex> index;   // null: none (some checks and cross-checks are skipped)
        std::shared_ptr<const ClassSnapshot> classes;
        std::function<std::string(const std::wstring&)> textOf;
    };

    class ClassEditBackend
    {
    public:
        virtual ~ClassEditBackend() = default;
        virtual std::string language() const = 0;

        // Why a member can't be edited from the views ("" when it can): it comes from a macro, an #if branch...
        virtual std::string notEditable(const classmodel::Type& owner, const std::string& memberId) const = 0;
        // The bases' virtual methods `classId` doesn't override yet: (method id, label), nearest base first.
        virtual std::vector<std::pair<std::string, std::string>> overridable(const ClassSnapshot& classes,
                                                                             const std::string& classId) const = 0;
        // The comment above a member's declaration, as text without its markers ("" for none).
        virtual std::string commentOf(const std::string& classId, const std::string& memberId, const EditContext& context) const = 0;
        // The checks to run after the edit (its parameters captured), from what the model says before it.
        virtual std::vector<EditCheck> checksFor(const MemberEditRequest& request, const EditContext& context) const = 0;
        // The edit, its label, subjects and checksFor(). False and `error` (for the status bar) when it can't be made.
        virtual bool plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                          std::string& error) const = 0;
    };
}
