#pragma once

// The member-edit commands both class views offer (CL-3b): the same menu items, prompts and keyboard steps from a
// diagram row and a Symbols row. Free functions (a stateless builder); the views own their menus.

#include "ClassEditBackend.h"

#include <classmodel/classmodel.h>

#include <functional>
#include <string>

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
        enum class Ask { None, AddField, AddMethod, Initializer, Comment };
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

    // Asks for what the action needs (a declaration, an initializer, the comment: `comment` is its current text).
    // False when cancelled or left empty where text is needed.
    bool askMemberEditText(newui::View* owner, const ClassSnapshot& classes, MemberEditAction& action, const std::string& comment);

    // Alt+Up/Down: the member to the next access level (step -1 toward public). False at the end, or not a member.
    bool accessStep(const classmodel::Type& type, const std::string& memberId, int step, MemberEditRequest& request);
    // Alt+Shift+Up/Down: the member past its neighbour of the same kind and access. False at the end.
    bool orderStep(const classmodel::Type& type, const std::string& memberId, int step, MemberEditRequest& request);
    // The access a member has now; false when `memberId` isn't one of the type's own members.
    bool memberAccess(const classmodel::Type& type, const std::string& memberId, classmodel::Access& access, bool& isField);
}
