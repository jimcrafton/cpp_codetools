#pragma once

// The checks a C++ class edit's rename runs, for a rename planned elsewhere (CppSymbolQueries): what it couldn't change, and
// the compile check over the files it touched. Implemented with the class edits' own, in CppClassEditBackend.cpp.

#include "ClassEdits.h"

#include <cpptools_codegen/projectedits.h>

#include <functional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    struct CppRenameToCheck
    {
        std::string nearFile;     // the check parses the files nearest this one first
        std::string oldName;
        std::vector<cpptools_codegen::FileText> changed;
        std::vector<std::string> alsoCompiled;   // files with a use it couldn't change
        std::vector<cpptools_codegen::Unreached> leftovers;
        cpptools_codegen::FileTexts texts;       // the leftovers' files, before the rename
        std::function<std::vector<std::string>(const std::string&)> flags;   // empty: cpptools::compileFlagsFor
    };
    // Adds the checks, and what they read, to the edit.
    void addCppRenameChecks(ClassEdit& edit, const CppRenameToCheck& rename);
}
