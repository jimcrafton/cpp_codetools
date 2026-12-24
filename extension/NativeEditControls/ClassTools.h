#pragma once

// The class_* MCP tools' work (docs/class-view-plan.md §6, CL-5): the class model read as plain data, and class_edit's
// operations turned into ClassEdits requests, applied as one undo step a call. Called on the UI thread.

#include "ClassEdits.h"
#include "ExplorerClasses.h"

#include <mcp/json.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    // class_find: classes whose qualified name contains `filter` (any case), compact.
    void findClasses(mcp::ResultBuilder& b, const ClassSnapshot& classes, const std::string& filter, std::size_t limit);
    // class_info: one class (by qualified or plain name). False and `error` when there is no such class or the name is
    // ambiguous.
    bool describeClass(mcp::ResultBuilder& b, const ClassSnapshot& classes, const std::string& name, bool inherited, std::string& error);
    // class_relations: the relation graph around a class, `depth` steps out (both directions).
    bool describeRelations(mcp::ResultBuilder& b, const ClassSnapshot& classes, const std::string& name, std::size_t depth,
                           std::string& error);

    // The class with this name: qualified, or plain when only one class has it. Null and `error` otherwise.
    const classmodel::Type* classNamed(const ClassSnapshot& classes, const std::string& name, std::string& error);

    // The class model now, these files read as they are (path, text): what each operation plans on.
    using ClassesNow = std::function<std::shared_ptr<const ClassSnapshot>(const std::vector<std::pair<std::wstring, std::wstring>>&)>;

    struct ClassToolEdit
    {
        bool ok = false;
        std::string error;                 // which operation and why; nothing was changed
        std::uint64_t id = 0;              // the undo step (ClassEdits)
        std::string undo;                  // its label
        std::vector<std::string> done;     // each operation in words ("Added field shapes_ (has many Shape, owned) to Canvas")
        std::vector<std::wstring> files;   // the files the call changed
    };
    // class_edit: every operation in order, each planned on the result of the one before, as one undo step. All or
    // nothing: a refused operation takes back the ones before it. `who` starts the undo step's label ("Claude").
    ClassToolEdit runClassEdit(ClassEdits& edits, const json5::value& operations, const ClassesNow& classesNow, const std::string& who);
}
