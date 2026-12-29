#pragma once

// bob's answers about a name (Workspace::references, prepareRename, rename) in the terms every language shares
// (SymbolQueries.h). Free functions on plain data.

#include <SymbolQueries.h>

#include <build/bobanalysis.h>
#include <cpptools/semantictokens.h>

#include <functional>
#include <string>
#include <vector>

namespace codetools::bobsymbols
{
    // A file's text as bob read it.
    using TextOf = std::function<std::string(const std::string& path)>;

    CodeToolsVsix::RenameRefusal toRefusal(const build::BobRefusal& refusal);
    CodeToolsVsix::SymbolReferences toReferences(const build::BobReferences& found, const TextOf& textOf);
    CodeToolsVsix::RenameStart toRenameStart(const build::BobPrepareRename& prepared);
    // An outline as one list: messages as "Shape>>area", fields and members as "Shape.size"; units, imports and sections
    // aren't in it.
    void addEntries(const std::string& file, const std::vector<build::BobOutlineItem>& items, const std::string& within,
                    std::vector<CodeToolsVsix::SymbolEntry>& out);
    // What bob says of names, in the kinds and modifiers every language's colors share: a protocol is a concept, a message a
    // method, a constant a read-only global, abstract is virtual. A changing message has no mark of its own.
    std::vector<cpptools::SemanticToken> toSemanticTokens(const std::vector<build::BobToken>& tokens);
    // The edit is one undo step labelled "Rename old to new".
    CodeToolsVsix::SymbolRename toRename(const build::BobRename& renamed, const std::string& oldName, const std::string& newName,
                                         const TextOf& textOf);
}
