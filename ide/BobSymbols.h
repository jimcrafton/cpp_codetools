#pragma once

// bob's answers about a name (Workspace::references, prepareRename, rename) in the terms every language shares
// (SymbolQueries.h). Free functions on plain data.

#include <SymbolQueries.h>

#include <build/bobanalysis.h>

#include <functional>
#include <string>

namespace codetools::bobsymbols
{
    // A file's text as bob read it.
    using TextOf = std::function<std::string(const std::string& path)>;

    CodeToolsVsix::RenameRefusal toRefusal(const build::BobRefusal& refusal);
    CodeToolsVsix::SymbolReferences toReferences(const build::BobReferences& found, const TextOf& textOf);
    CodeToolsVsix::RenameStart toRenameStart(const build::BobPrepareRename& prepared);
    // The edit is one undo step labelled "Rename old to new".
    CodeToolsVsix::SymbolRename toRename(const build::BobRename& renamed, const std::string& oldName, const std::string& newName,
                                         const TextOf& textOf);
}
