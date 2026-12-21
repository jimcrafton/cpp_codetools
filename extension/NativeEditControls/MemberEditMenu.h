#pragma once

// The member-edit commands both class views offer (CL-3b): the same menu items, prompts and keyboard steps from a
// diagram row and a Symbols row. Free functions (a stateless builder); the views own their menus.

#include "ClassEditBackend.h"

#include <classmodel/classmodel.h>
#include <cpptools_codegen/projectedits.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace newui
{
    class MenuItem;
    class View;
}

namespace CodeToolsVsix
{
    struct ClassSnapshot;

    // A chosen command: the request, and what to ask the user first.
    struct MemberEditAction
    {
        // Rename and FieldType edit in place where the view can (InlineEditField), else in a dialog.
        enum class Ask { None, AddField, AddMethod, Initializer, Comment, Rename, FieldType, Signature };
        MemberEditRequest request;
        Ask ask = Ask::None;
    };

    // What was right-clicked: a member (memberId), a band (memberId "", band set) or the class (neither).
    struct MemberMenuPlace
    {
        std::string classId;
        std::string memberId;
        bool isBand = false;
        classmodel::Access band = classmodel::Access::Public;
    };

    // Adds the edit items for `place` to `menu` (nothing when the class isn't in `classes`). `chosen` runs from the
    // item's click, while the menu is still open: post the real work.
    void addMemberEditItems(newui::MenuItem& menu, const ClassSnapshot& classes, const ClassEditBackend* backend,
                            const MemberMenuPlace& place, const std::function<void(const MemberEditAction&)>& chosen);

    // The ownership and multiplicity of a field that holds a class (§5.3, CL-4): owns by value, owns (unique_ptr),
    // shares, weak, refers; one, optional, many, keyed. Each item shows the type it writes and is a FieldType edit; an
    // "owns (raw)?" field also gets the fix (unique_ptr, its deletes removed). False (nothing added) for a field that
    // holds no class.
    // A field's relationship shape as the menu reads it (a component's owned `T*` is Unique), and whether it is
    // "owns (raw)?". False for a field that holds no class.
    bool fieldShape(const ClassSnapshot& classes, const std::string& classId, const std::string& memberId,
                    cpptools_codegen::RelationShape& now, bool& raw);
    // `now` with another ownership, as the menu writes it (refers is never a component's; owns by value isn't optional).
    cpptools_codegen::RelationShape withOwnership(const cpptools_codegen::RelationShape& now, cpptools_codegen::Ownership ownership);
    bool addOwnershipItems(newui::MenuItem& menu, const ClassSnapshot& classes, const MemberMenuPlace& place,
                           const std::function<void(const MemberEditAction&)>& chosen);

    // What the action asks the host for first (the comment, a field's type, the parameters), or none.
    bool needsMemberText(const MemberEditAction& action, MemberText& what);
    // The current name a rename starts from.
    std::string currentName(const ClassSnapshot& classes, const MemberEditRequest& request);

    // Asks for what the action needs (a declaration, an initializer, a name, a type, the parameters). `current` is
    // the member's text needsMemberText named (parameters one a line). False when cancelled or left empty.
    bool askMemberEditText(newui::View* owner, const ClassSnapshot& classes, MemberEditAction& action, const std::string& current);

    // Type names for a field's type as typed so far: the project's classes and the built-in types, best first.
    std::vector<std::string> typeCompletions(const ClassSnapshot& classes, const std::string& typed, std::size_t limit);

    // Alt+Up/Down: the member to the next access level (step -1 toward public). False at the end, or not a member.
    bool accessStep(const classmodel::Type& type, const std::string& memberId, int step, MemberEditRequest& request);
    // Alt+Shift+Up/Down: the member past its neighbour of the same kind and access. False at the end.
    bool orderStep(const classmodel::Type& type, const std::string& memberId, int step, MemberEditRequest& request);
    // The access a member has now; false when `memberId` isn't one of the type's own members.
    bool memberAccess(const classmodel::Type& type, const std::string& memberId, classmodel::Access& access, bool& isField);
}
