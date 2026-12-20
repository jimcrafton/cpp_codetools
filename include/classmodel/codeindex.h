#pragma once

// What the checks after a class edit read about the code (docs/class-view-plan.md §5.1, §7): references to an id,
// declarations of an id, the members of a class, and declarations with their extents in a file. Language-neutral and
// read-only: one view of the code at one moment, safe to read from any thread. The C++ index snapshot implements it
// (cpptools::IndexSnapshot); bob's will come from bobc. Standard library only.

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace classmodel {

// What a reference does with what it names.
enum class ReferenceUse { Read, Write, Call, Type, Other };

struct CodeReference {
    std::string file;            // as the index keys it
    std::size_t line = 0;        // 1-based, of the name's start
    std::size_t column = 0;      // 1-based, in bytes
    std::size_t offset = 0;      // bytes into the file's text as read
    std::size_t endOffset = 0;   // just past the name
    ReferenceUse use = ReferenceUse::Other;
    bool inMacro = false;        // written inside a macro's definition
};

enum class DeclarationKind { Type, Method, Field, Function, Variable, Namespace, Other };

// A declaration and its extent (the whole of it, a body included).
struct CodeDeclaration {
    std::string id;
    std::string name;
    std::string qualifiedName;
    DeclarationKind kind = DeclarationKind::Other;
    std::string parentId;        // the enclosing class or namespace ("" at the top level)
    std::string file;
    std::size_t line = 0;        // of its name
    std::size_t column = 0;
    std::size_t startLine = 0;   // its extent; 0: unknown
    std::size_t startOffset = 0;
    std::size_t endLine = 0;
    std::size_t endOffset = 0;   // just past it
    bool isDefinition = false;
};

class CodeIndex {
public:
    virtual ~CodeIndex() = default;

    virtual std::vector<CodeReference> referencesTo(const std::string& id) const = 0;
    virtual std::vector<CodeDeclaration> declarationsOf(const std::string& id) const = 0;
    virtual std::vector<CodeDeclaration> membersOf(const std::string& classId) const = 0;
    virtual std::vector<CodeDeclaration> declarationsIn(const std::string& file) const = 0;
    // Whether two views saw the same code (a check run on one needn't run again on the other).
    virtual bool sameAs(const CodeIndex& other) const = 0;
    // Whether `file` includes `header`, directly or through other includes (false when it can't tell).
    virtual bool reaches(const std::string& file, const std::string& header) const { (void)file; (void)header; return false; }
    // Whether what it holds for `file` (declarations, extents) was read from exactly `text`; false when it can't tell.
    // Every file it read (as it spells them). Empty when it can't say.
    virtual std::vector<std::string> files() const { return {}; }
    virtual bool readText(const std::string& file, const std::string& text) const { (void)file; (void)text; return false; }

    // The innermost declaration whose extent in `file` holds `offset` and whose kind is one of Type, Method or Function
    // (what code at that place belongs to); empty id when none.
    CodeDeclaration enclosing(const std::string& file, std::size_t offset) const;
};

} // namespace classmodel
