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
    // Or (a template's) after the class in the header: the line naming it there; 0: not there.
    std::size_t headerDefinitionLine = 0;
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
    // The .cpp is left with only includes, comments and namespace braces (a class made a template): it can go.
    bool sourceEmptied = false;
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
// with `defaultValue` written in the class's declaration only). One from the old list with a `declaration` is that
// parameter retyped (its default kept unless `defaultValue` is given; the calls keep passing it). Declaration and definition; call sites are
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
// A base as the class's base list writes it, template arguments included ("Holder<T>" for a base named Holder, which
// is how a class template has to call it); "" if the list doesn't name it. `baseName` may be qualified ("geo::Holder").
std::string baseAsWritten(const std::string& header, const ClassTarget& owner, const std::string& baseName);
// The class's field names in declaration order.
std::vector<std::string> fieldOrder(const std::string& header, const ClassTarget& owner);

// --- CL-3d ---

// A name the user typed as a C++ identifier (not a keyword).
bool isCppIdentifier(const std::string& name);
// "LineSegment" -> "line_segment", "HTTPServer" -> "http_server".
std::string snakeCase(const std::string& name);
// A new class's file name (no extension), named as a neighbouring class's file is: "Circle" when Shape is in Shape.h,
// "circle" when in shape.h, else snake_case.
std::string fileStemFor(const std::string& className, const std::string& neighbourStem, const std::string& neighbourClass);

// A new class's files: an empty class in `scope` ("geo", "geo::shapes"; "" global), a template when it has parameters
// ("typename T"; then there is no source). Formatted with the .clang-format above each path.
struct NewClassRequest {
    std::string name;
    std::string scope;
    std::vector<std::string> templateParams;
    std::string headerPath;
    std::string sourcePath;
    std::string include;          // how the source includes the header ("geo/circle.h")
    std::string newline = "\n";
};
struct NewClassFiles {
    std::string header;
    std::string source;           // "" for a template
};
NewClassFiles newClassFiles(const NewClassRequest& request);

// Makes a class a template: `template <parameter>` before it, and its definitions in `source` moved after it in the
// header (with the head and `Box<T>::`), with the source's includes the header lacks. sourceEmptied says when what is
// left of the .cpp can go.
MemberEditResult planMakeTemplate(const MemberEditFiles& files, const ClassTarget& owner, const std::string& parameter);
// Another parameter ("int N"): the class's head, and the heads and qualifiers of its definitions after it. A class that
// isn't a template becomes one (planMakeTemplate).
MemberEditResult planAddTemplateParameter(const MemberEditFiles& files, const ClassTarget& owner, const std::string& parameter);
// A parameter renamed in the class and its definitions after it. Refused when the new name is used there already.
MemberEditResult planRenameTemplateParameter(const MemberEditFiles& files, const ClassTarget& owner, const std::string& from,
                                             const std::string& to);
// Not a template: the head goes and the definitions after the class move to `source` (made when empty: it includes
// `include`, and wraps them in `scope`). Refused while the members use the parameters.
MemberEditResult planRemoveTemplate(const MemberEditFiles& files, const ClassTarget& owner, const std::string& include,
                                    const std::string& scope);
// A method made a member template (`template <parameter>` on its declaration and definition; one in the .cpp moves to
// the header), or back (refused while it uses the parameter; a definition after a class that isn't a template goes
// back to the .cpp at `place`, or is made inline when there is none).
MemberEditResult planMemberTemplate(const MemberEditFiles& files, const MemberTarget& method, bool on, const std::string& parameter,
                                    const DefinitionPlace& place = {});
// The member template's head as written ("template <typename U>"); "" for a method that isn't one.
std::string memberTemplateHeadOf(const std::string& header, const MemberTarget& method);
// A method's return type, in its declaration and definition.
MemberEditResult planReturnType(const MemberEditFiles& files, const MemberTarget& method, const std::string& type);
std::string returnTypeOf(const std::string& header, const MemberTarget& method);
// A parameter renamed (by index) in the declaration, the definition and the body's uses of it; an unnamed one gets the
// name. Refused when another parameter has the name or the body uses it.
MemberEditResult planRenameParameter(const MemberEditFiles& files, const MemberTarget& method, std::size_t index,
                                     const std::string& newName);
// The parameters' names as the declaration writes them ("" for an unnamed one).
std::vector<std::string> parameterNamesOf(const std::string& header, const MemberTarget& method);

// Moves class `className` from namespace `oldScope` to `newScope` ("" for the global one) in its header and source: a
// block holding only the class (and its definitions) is renamed; in a shared block the class gets its own block, the
// old one closed and reopened around it. `old::Name` qualifiers in the two files change too. Uses elsewhere are the
// caller's (references).
MemberEditResult planMoveNamespace(const MemberEditFiles& files, const std::string& className, const std::string& oldScope,
                                   const std::string& newScope);

// Inherits from (CL-4, §4): `base` ("geo::Shape") added to the class's bases with `access`: ` : public Shape` or
// `, public Shape` after the others. Refused when the class names it already, or is the base itself.
MemberEditResult planAddBase(const MemberEditFiles& files, const ClassTarget& owner, const std::string& base, MemberAccess access);

// A member as written, to move or copy it to another class (CL-4, §5.4).
struct MemberCopy {
    bool ok = false;
    std::string error;
    std::string name;
    bool isMethod = false;
    MemberAccess access = MemberAccess::Public;
    std::string lines;              // its declaration lines (the comment above included), the class's member indent taken off
    std::string definitionHead;     // its definition outside the class: what comes before the qualifier ("void ")
    std::string definitionTail;     // and from the name on ("draw() const\n{\n...\n}"); both "" when it has none
};
// Refused for a member defined after a class template's body (move it by hand).
MemberCopy copyOfMember(const MemberEditFiles& files, const MemberTarget& member);
// Puts a copied member in the class: its lines at the end of its access's section (reindented), its definition, qualified
// for this class, at the place in the .cpp. Refused when the class has a member of that name, or no .cpp for a
// definition.
MemberEditResult planPutMember(const MemberEditFiles& files, const ClassTarget& owner, const MemberCopy& member,
                               const DefinitionPlace& place = {});

// The class's uses elsewhere (`offsets`: where its name is written in `text`) after Move to Namespace: `old::Name`
// becomes `new::Name` (`using old::Name;` with it); a bare use the file itself makes visible (inside `namespace old`,
// or after its own `using old::Name;` / `using namespace old;`) becomes `new::Name`. A bare use that depends on a
// using-directive the file doesn't hold (from a header) is left: listed in `left`.
struct MoveUsesResult {
    std::string text;
    std::vector<std::size_t> left;
};
MoveUsesResult moveUsesInFile(const std::string& text, const std::vector<std::size_t>& offsets, const std::string& className,
                              const std::string& oldScope, const std::string& newScope);

} // namespace cpptools_codegen
