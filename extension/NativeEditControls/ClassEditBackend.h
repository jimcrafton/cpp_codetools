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

namespace cmakemodel { struct Model; }

namespace CodeToolsVsix
{
    struct ClassSnapshot;

    // One parameter of a method's new list (Change Signature): from the old list (`from`, its index) or new
    // (`declaration` "bool snap", written with `defaultValue` in the class; `valueAtCalls` is what each call passes,
    // "" passes nothing and leans on the default).
    struct MemberEditParameter
    {
        int from = -1;
        std::string declaration;
        std::string defaultValue;
        std::string valueAtCalls;
    };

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
            Rename,        // memberId (or the class when "") to `text`, at every use (CL-3c)
            FieldType,     // a field's type to `text`; `.` / `->` at its uses when it changes between value and pointer
            Signature,     // a method's parameters to `parameters`: declaration, definition, overrides, call sites
            // CL-3d
            NewClass,      // a class `text` in `scope`: its files (a template, header only, when `text2` names a
                           // parameter), and its .cpp in the CMake target; classId "" (`nearClassId`: where it goes)
            TemplateParameter,       // add `text` ("typename T", "int N"), making the class a template if it isn't
            RenameTemplateParameter, // `text2` to `text`
            NotTemplate,             // the class stops being a template
            MemberTemplate,          // memberId gets (`on`) or loses `template <text>`
            ReturnType,              // a method's return type to `text`
            RenameParameter,         // memberId's parameter `index` to `text`
            MoveNamespace,           // the class to namespace `text` ("" global), its uses with it
            // CL-4
            AddRelationship,         // a field in classId for nearClassId: `text` the choice ("has-many-owned", ...),
                                     // `text2` its name ("" from the target's), `scope` a Keyed key type
            AddBase,                 // classId derives from nearClassId with `access`
            TransferMember,          // memberId to nearClassId: `text` "pull", "push", "move" or "copy"; a move reaches
                                     // it through classId's field of that type, or one added from `text2`
                                     // ("std::unique_ptr<Document> document_")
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
        std::vector<MemberEditParameter> parameters;
        // CL-3d
        std::string text2;                // NewClass: a template parameter ("typename T"), or ""; RenameTemplateParameter: the old name
        std::string scope;                // NewClass: its namespace ("geo::shapes"; "" global)
        std::string nearClassId;          // NewClass: a class beside it (its folder, file naming and target)
        std::string folder;               // NewClass: the folder its files go in (a Symbols folder row); "" beside nearClassId
        std::string language = "c++";     // NewClass: the back end that makes it
        std::size_t index = 0;            // RenameParameter
        // FieldType, ReturnType: a parameter to add to the class first ("typename X"; it becomes a template if it isn't).
        std::string addTemplateParameter;
        // Signature: a new parameter without a default needs no value at the calls (each call is then an error until it
        // passes one).
        bool callsMayFail = false;
        // FieldType from a raw pointer to unique_ptr: the `delete`s of it go (the "owns (raw)?" fix).
        bool removeDeletes = false;
    };

    // What planning reads: the class model, and a file's text as an edit would see it (its open buffer, else the disk).
    struct EditContext
    {
        std::shared_ptr<const classmodel::CodeIndex> index;   // null: none (some checks and cross-checks are skipped)
        std::shared_ptr<const ClassSnapshot> classes;
        std::function<std::string(const std::wstring&)> textOf;
        // The index after it has read `text` for `file` (asked of whoever keeps the index; it waits briefly). Null result
        // or no function: it couldn't.
        std::function<std::shared_ptr<const classmodel::CodeIndex>(const std::string& file, const std::string& text)> reindex;
        // The project's C/C++ files the index doesn't read (a rename looks for the old name in them); none when unset.
        std::function<std::vector<std::string>()> unindexedFiles;
        // The CMake project (CL-3d): a new .cpp goes in a target, a removed one comes out. Null: no CMake.
        std::shared_ptr<const cmakemodel::Model> cmake;
        std::string projectRoot;
    };

    class ClassEditBackend
    {
    public:
        virtual ~ClassEditBackend() = default;
        virtual std::string language() const = 0;

        // Whether plan() knows the operation at all: the views leave out what it doesn't.
        virtual bool supports(MemberEditRequest::Op op) const { (void)op; return true; }
        // Why a member can't be edited from the views ("" when it can): it comes from a macro, an #if branch...
        virtual std::string notEditable(const classmodel::Type& owner, const std::string& memberId) const = 0;
        // The bases' virtual methods `classId` doesn't override yet: (method id, label), nearest base first.
        virtual std::vector<std::pair<std::string, std::string>> overridable(const ClassSnapshot& classes,
                                                                             const std::string& classId) const = 0;
        // A member's text as it is now: the comment above it (without its markers), a field's type, or a method's
        // parameters as written, one a line (defaults kept). "" when there is none.
        virtual std::string memberText(const std::string& classId, const std::string& memberId, MemberText what,
                                       const EditContext& context) const = 0;
        // The checks to run after the edit (its parameters captured), from what the model says before it.
        virtual std::vector<EditCheck> checksFor(const MemberEditRequest& request, const EditContext& context) const = 0;
        // The edit, its label, subjects and checksFor(). False and `error` (for the status bar) when it can't be made.
        virtual bool plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                          std::string& error) const = 0;
    };
}
