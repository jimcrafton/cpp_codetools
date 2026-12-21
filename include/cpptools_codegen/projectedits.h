#pragma once

// Edits that reach every use of a member or class across the project (docs/class-view-plan.md CL-3c): rename, the
// member access after a field that changes between value and pointer, and the arguments at a method's call sites. The
// places come from the index (reference sites); each is checked against the text before it is changed, and one that
// can't be changed here (inside a macro, or the text isn't what the index said) is listed, never changed silently.
// Standard library types only.

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace cpptools_codegen {

// Why `name` can't be a C++ identifier ("" when it can): empty, a keyword, a character that isn't allowed.
std::string identifierProblem(const std::string& name);

// A place where the name is written: the index's reference site or a declaration's name.
struct NameSite {
    std::string file;
    std::size_t offset = 0;   // the name's first byte (a destructor's site may start at its '~')
    std::size_t line = 0;     // 1-based
    std::size_t column = 0;   // 1-based
    bool inMacro = false;     // inside a macro's definition, or a macro's use standing for it
};

// A file's text before and after; only changed files are returned.
struct FileText {
    std::string path;
    std::string before;
    std::string after;
};

// A place the edit didn't change, and why ("not renamed: inside macro DRAW_ALL").
struct Unreached {
    std::string file;
    std::size_t line = 0;
    std::size_t column = 0;
    std::string message;
    bool isError = false;   // an error the edit causes there (a warning when false)
};

struct ProjectEditResult {
    bool ok = false;
    std::string error;
    std::vector<FileText> files;
    std::vector<Unreached> unreached;
};

// The texts an edit reads, by path (as the sites name them).
using FileTexts = std::map<std::string, std::string>;

// The macro a site is in: the name of the #define holding `offset`, else the identifier at `offset` (a macro's use);
// "" when neither.
std::string macroAt(const std::string& text, std::size_t offset);

// Every site where the text is `oldName` as a whole word becomes `newName` (sites listed twice count once). A site in
// a macro, or where the text isn't the name, is listed in `unreached` ("not renamed: ...").
// The whole-word uses of `name` in `files` that no site covers: what references can't see (a call through a template
// parameter: "may use 'shapeAt' (in a template?): geo.cpp:88"). Comments and strings are skipped; a use in a #define is
// "may use 'x' (in macro M)", left out when a site in a macro already named M.
std::vector<Unreached> uncoveredUses(const FileTexts& texts, const std::vector<std::string>& files, const std::vector<NameSite>& sites,
                                     const std::string& name);

ProjectEditResult planRename(const FileTexts& texts, const std::vector<NameSite>& sites, const std::string& oldName,
                             const std::string& newName);

// After each use of field `name`: `.` becomes `->` (toPointer) or `->` becomes `.` when a member of the field is used
// (`shape.path_.size()`). Other uses don't change (the compile check reports what they need).
ProjectEditResult planMemberAccess(const FileTexts& texts, const std::vector<NameSite>& uses, const std::string& name,
                                   bool toPointer);

// One parameter of the new list, for the call sites: `from` is its index in the old list (-1: new), and `value` what a
// call passes for a new one ("" passes nothing: the default is used).
struct CallArgument {
    int from = -1;
    std::string value;
};

// Each call of method `name` gets its arguments in the new order: an old one moved or dropped, a new one's value put
// in. A site that isn't a call (`&Shape::draw`), is in a macro, or leaves out an argument that a later one needs, is
// listed.
ProjectEditResult planCallSites(const FileTexts& texts, const std::vector<NameSite>& calls, const std::string& name,
                                const std::vector<CallArgument>& arguments);

// Whether a type is used through `->`: a raw pointer, or std::unique_ptr / shared_ptr.
bool arrowType(const std::string& type);
// Whether a type holds the named class whole (not through a pointer or reference): a value, or a smart pointer, which
// needs the class's definition where it is destroyed. "Shape*" and "const Shape&" don't.
bool needsDefinition(const std::string& type, const std::string& className);
// The names a type mentions, qualifiers kept: "std::unique_ptr<ns::Shape>" gives std::unique_ptr and ns::Shape.
std::vector<std::string> namesIn(const std::string& type);
// The text with `#include "spelled"` after its last #include (else after #pragma once and a leading comment); as it was
// when it includes that already.
std::string withInclude(const std::string& text, const std::string& spelled);
// The standard headers what a type (or a declaration) names needs: "std::vector<std::unique_ptr<Shape>>" gives <memory>
// and <vector> (sorted, each once).
std::vector<std::string> standardHeadersFor(const std::string& type);
// The text with `#include <header>`, sorted into its system-include block (the first run of `#include <...>` lines); with
// none, a new block after #pragma once (else after the last #include, else at the top), a blank line after it. As it
// was when it includes the header already.
std::string withSystemInclude(const std::string& text, const std::string& header);

// The text with a forward declaration (`class Shape;`, inside `namespace ns { }` for ns::Shape) at file scope after its
// #includes; as it was when the text declares it already.
std::string withForwardDeclaration(const std::string& text, const std::string& qualifiedName, bool isStruct);

// Relationships (CL-4, docs/class-view-plan.md §4, §5.3): what a field holds, read from its type and written back.
enum class Ownership { Value, Unique, Shared, Weak, Refers };
enum class Count { One, Optional, Many, Keyed };
struct RelationShape {
    Ownership ownership = Ownership::Value;
    Count count = Count::One;
    std::string target;      // the class as written ("Shape", "geo::Shape")
    std::string key;         // Keyed: the key type ("" writes std::string)
    std::string container;   // Many / Keyed: as written ("std::vector", "std::map"); "" writes those
    bool component = false;  // a newui component: owned is `T*` (its owner frees it)
};
// The type a shape writes: "std::vector<std::unique_ptr<Shape>>", "std::optional<Shape>", "Shape*".
std::string relationType(const RelationShape& shape);
// The shape a type has; false when it names nothing (a template parameter pack, an empty type). `T*` reads as Refers.
bool relationShapeOf(const std::string& type, RelationShape& shape);
// A field's name for a target: "Shape" gives shape_ (many: shapes_); a qualified name's last part.
std::string relationFieldName(const std::string& target, bool many);

// The choices of drawing a relationship (§4), each with the shape it writes (Inherits writes a base, no field).
enum class RelationChoice { HasOneOwned, HasOneValue, HasManyOwned, HasManyValue, Keyed, RefersOne, RefersMany, Shares, Weak, Inherits };
RelationShape shapeForChoice(RelationChoice choice, const std::string& target, const std::string& key, bool component);

// A field's uses after its type changes from `fromType` to `toType` (§5.3's table): `.` <-> `->` between value and
// pointer; make_unique <-> make_shared where it is created; `new T(...)` becomes make_unique/make_shared when a raw
// pointer becomes owning; `.lock()` added (shares -> weak) or dropped (weak -> shares). Listed (`unreached`): a creation
// left with nothing owning it (owns -> refers, an error), a `delete` of an object the field now owns (a warning; with
// `removeDeletes`, the `delete` statement goes instead: the "owns (raw)?" fix). The field's declaration isn't a use.
ProjectEditResult planOwnershipUses(const FileTexts& texts, const std::vector<NameSite>& uses, const std::string& name,
                                    const std::string& fromType, const std::string& toType, bool removeDeletes);

// The uses of a member moved to another class, reached through the field `via` (CL-4, §5.4): `path_` becomes
// `document_->path_` (`document_.path_` when !arrow), `canvas.path_` becomes `canvas.document_->path_`. Declarations
// aren't uses; a qualified use (`Canvas::path_`) or one in a macro is listed.
ProjectEditResult planUsesThrough(const FileTexts& texts, const std::vector<NameSite>& uses, const std::string& name,
                                  const std::string& via, bool arrow);

// The top-level pieces of a parenthesized list's inside (commas inside (), [], {} or <> of a template don't split),
// trimmed; an empty list gives none.
std::vector<std::string> splitArguments(const std::string& inside);

}  // namespace cpptools_codegen
