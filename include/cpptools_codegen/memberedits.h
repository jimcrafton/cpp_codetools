#pragma once

// The member edits of the class view and diagrams (docs/class-view-plan.md §5.1, §5.2, §5.5, CL-3b). Each planner
// takes the texts of a class's header (and of the .cpp its methods are defined in) and gives back the texts after the
// edit: what a careful person would have typed. Comments, attributes and a macro line attached to a declaration move
// with it; nothing else in the file changes. Only the lines an edit writes are formatted, with the .clang-format found
// above the file (none found: left as written). Standard library types only.

#include "cpptools_codegen/classinsertion.h"

#include <cstddef>
#include <string>
#include <vector>

namespace cpptools_codegen {

// The files an edit reads and writes. `source` may be empty (no .cpp: definitions then go in the class).
struct MemberEditFiles {
    std::string headerPath;
    std::string header;
    std::string sourcePath;
    std::string source;
};

// A class: its unqualified name, the line its definition starts on (to pick among classes of the same name; 0: the
// first) and its qualified name (for definitions written where nothing qualifies them).
struct ClassTarget {
    std::string name;
    std::size_t line = 0;
    std::string qualifiedName;
};

// A member of that class, found by name nearest the line its declaration names it on.
struct MemberTarget {
    ClassTarget owner;
    std::string name;
    std::size_t line = 0;
    bool isMethod = false;
    // Methods: where it is defined outside the class (the line naming it in `source`); 0: not there.
    std::size_t definitionLine = 0;
};

// Where new definitions go in `source`: after the definition named here (the class's last), else at the end.
struct DefinitionPlace {
    std::string afterName;
    std::size_t afterLine = 0;
};

struct MemberEditResult {
    bool ok = false;
    std::string error;            // why not, when !ok: shown to the user
    std::string header;           // the texts afterwards (unchanged ones as given)
    std::string source;
    bool headerChanged = false;
    bool sourceChanged = false;
};

// One replacement that turns `before` into `after` (the common start and end left out).
struct TextReplacement {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::string text;
};
TextReplacement replacementBetween(const std::string& before, const std::string& after);

// Access (§5.2). A method moves to the end of the last section with that access (one is made before the closing brace
// if there is none); its definition doesn't change. A field keeps its place, with labels around it (declaration order
// is layout order), unless `moveField`: then it moves like a method.
MemberEditResult planChangeAccess(const MemberEditFiles& files, const MemberTarget& member, MemberAccess access,
                                  bool moveField = false);

// Order: the member moves to just before (or after) `anchor`, with what is attached to it.
MemberEditResult planMoveMember(const MemberEditFiles& files, const MemberTarget& member, const MemberTarget& anchor,
                                bool after);

// The method toggles, on the declaration and the definition.
enum class MethodToggle { Virtual, Const, Static, Override, Pure };
MemberEditResult planToggle(const MemberEditFiles& files, const MemberTarget& method, MethodToggle toggle, bool on,
                            const DefinitionPlace& place = {});

// A field's default member initializer: "0" writes `= 0`; text starting with '=' or '{' is written as given; "" removes it.
MemberEditResult planInitializer(const MemberEditFiles& files, const MemberTarget& field, const std::string& value);

// The comment above a declaration: replaced by `text` as // lines (one per line of text); "" removes it.
MemberEditResult planDocComment(const MemberEditFiles& files, const MemberTarget& member, const std::string& text);
// The comment above a declaration, without its markers (what planDocComment would write back).
std::string docCommentOf(const std::string& header, const MemberTarget& member);

// Add a field ("int count_ = 0") or a method ("void draw(Canvas& canvas) const") at the end of the access's section; a
// method gets an empty definition in `source` (in the class when there is no source).
MemberEditResult planAddField(const MemberEditFiles& files, const ClassTarget& owner, MemberAccess access,
                              const std::string& declaration);
MemberEditResult planAddMethod(const MemberEditFiles& files, const ClassTarget& owner, MemberAccess access,
                               const std::string& declaration, const DefinitionPlace& place = {});

// Delete a member: its declaration (an access label left with nothing under it goes too) and its definition.
MemberEditResult planDeleteMember(const MemberEditFiles& files, const MemberTarget& member);

// Implement: empty definitions in `source` for these declared-but-undefined methods.
MemberEditResult planImplement(const MemberEditFiles& files, const std::vector<MemberTarget>& methods,
                               const DefinitionPlace& place = {});

// Override: a base's virtual method, as its declaration is written there, and the base it is called through.
struct BaseMethod {
    std::string declaration;     // "virtual void draw(Canvas& canvas) const = 0" (the planner drops virtual and = 0)
    std::string baseQualifier;   // "Shape"
    bool isPure = false;
    MemberAccess access = MemberAccess::Public;
};
// `override` declarations (in each method's own access section) and definitions that call the base unless pure.
MemberEditResult planOverride(const MemberEditFiles& files, const ClassTarget& owner, const std::vector<BaseMethod>& methods,
                              const DefinitionPlace& place = {});

// A field's type (CL-3c): the declaration's type becomes `type` (specifiers such as static or mutable stay). Refused for a
// field declared with others.
MemberEditResult planFieldType(const MemberEditFiles& files, const MemberTarget& field, const std::string& type);
// The field's type as written ("" if not found).
std::string fieldTypeOf(const std::string& header, const MemberTarget& field);

// Change Signature (CL-3c): the new parameter list, each from the old list (`from`) or new (`declaration`, "int width",
// with `defaultValue` written in the class's declaration only). Declaration and definition; call sites are
// planCallSites' (projectedits.h).
struct SignatureParameter {
    int from = -1;
    std::string declaration;
    std::string defaultValue;
};
MemberEditResult planSignature(const MemberEditFiles& files, const MemberTarget& method, const std::vector<SignatureParameter>& parameters);
// The parameters as the class's declaration writes them ("int x", "int y = 0"); empty when none or not found.
std::vector<std::string> parametersOf(const std::string& header, const MemberTarget& method);

// A member's declaration as written (attributes and comments left out, no ';'), for BaseMethod; "" if not found.
std::string memberDeclaration(const std::string& header, const MemberTarget& member);

// A member's access as the text says now; false if it isn't found. Friends of the class, by the name they give.
bool memberAccessNow(const std::string& header, const MemberTarget& member, MemberAccess& access);
std::vector<std::string> friendsOf(const std::string& header, const ClassTarget& owner);
// The class's field names in declaration order.
std::vector<std::string> fieldOrder(const std::string& header, const ClassTarget& owner);

} // namespace cpptools_codegen
