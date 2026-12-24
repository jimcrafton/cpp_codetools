#pragma once

// A host's edit as the editors' undo steps keep it.

#include <scripting/idehosts.h>

#include <ClassEdits.h>

#include <newui/utils.h>

namespace codetools
{
    inline CodeToolsVsix::FileChange changeOf(const scripting::FileEdit& edit)
    {
        using Kind = CodeToolsVsix::FileChange::Kind;
        CodeToolsVsix::FileChange change;
        change.path = newui::utf8ToWide(edit.path);
        change.before = edit.before;
        change.after = edit.after;
        change.kind = edit.created ? Kind::Created : Kind::Edit;
        change.madeFolder = newui::utf8ToWide(edit.madeFolder);
        return change;
    }
}
