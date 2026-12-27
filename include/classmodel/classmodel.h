#pragma once

// The class model behind the class view, class diagrams and the Claude class tools (docs/class-view-plan.md §2):
// language-neutral types rebuilt from the code by one Provider per language, and the relations between them derived
// from member types by a rule table (rules.h). Standard library only.

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "classmodel/rules.h"

namespace classmodel {

enum class TypeKind { Class, Struct, Union, Enum, Interface /* bob protocol */, Record /* bob */, Alias };
enum class Access { Public, Readable /* a bob field anyone reads and only its class changes */, Protected, Private, None };

// Where a declaration is: its name (line, column), and the whole of it (firstLine .. endLine:endColumn, a body
// included; endColumn just past its last character).
struct SourceRange {
    std::string file;
    std::size_t line = 0;      // 1-based; 0: unknown
    std::size_t column = 0;
    std::size_t firstLine = 0; // 0: only the name is known
    std::size_t endLine = 0;
    std::size_t endColumn = 0;

    bool operator==(const SourceRange& other) const;
    bool operator!=(const SourceRange& other) const { return !(*this == other); }
};

// A type as a member uses it: a tree, outermost first ("std::vector<std::unique_ptr<Shape>>" is a Named vector whose
// argument is a Named unique_ptr whose argument is a Named Shape). The rule table reads it; `wrappers` and `targetId`
// are what the rules found (Model::update fills them).
struct TypeRef {
    enum class Kind { Named, Pointer, LReference, RReference, Array, TemplateParameter, Builtin, Other };
    Kind kind = Kind::Other;
    std::string spelling;                 // as written for a member's own type; the canonical spelling below it
    std::string name;                     // Named: the class or template, qualified ("std::vector", "shapes::Shape")
    std::string id;                       // Named: the declaration's id, when it is one of ours ("" otherwise)
    // Named, a class outside the project (a framework's): every base, transitively, as recorded when the member was
    // read. One of ours has none here: its bases are looked up live (Model::allBaseNames).
    std::vector<std::string> bases;
    // Named, a class outside the project: its declaration's id. Only a project rule that picks such a class out (a
    // newui component) makes it a relation target; other outside classes lead to no relation.
    std::string outsideId;
    std::vector<TypeRef> arguments;       // template arguments; the pointee or element for the others
    bool isConst = false;

    std::vector<std::string> wrappers;    // outermost first, as the rules followed them: {"std::vector", "std::unique_ptr"}
    std::string targetId;                 // the class the rules led to ("" when none of ours)

    bool operator==(const TypeRef& other) const;
    bool operator!=(const TypeRef& other) const { return !(*this == other); }
};

enum class Origin { Source, Macro, Conditional, Generated };   // §5.1: where a member came from

struct Field {
    std::string id;
    std::string name;
    TypeRef type;
    Access access = Access::None;
    bool isStatic = false;
    std::optional<std::string> initializer;   // the default member initializer as written, introducer included: "= 0", "{1, 2}"
    Origin origin = Origin::Source;
    SourceRange decl;
    // What the class's own code does with it (C++): `delete`s it, or creates it with itself as owner.
    bool deletedByClass = false;
    bool createdOwnedByClass = false;
    // What the rule table made of it, as of the last update (Model fills it; relations() reads it).
    Classification classification;

    bool operator==(const Field& other) const;
    bool operator!=(const Field& other) const { return !(*this == other); }
};

struct Method {
    std::string id;
    std::string name;
    std::string signature;                // "void draw(Canvas & canvas) const"
    TypeRef returns;
    Access access = Access::None;
    bool isStatic = false;
    bool isVirtual = false;
    bool isPure = false;
    bool isOverride = false;              // it overrides a base class method
    bool isConst = false;
    std::vector<std::string> templateParams;   // a member template's own parameters ("U"); empty for others
    Origin origin = Origin::Source;
    SourceRange decl;
    std::optional<SourceRange> definition;   // missing: declared, never defined

    bool operator==(const Method& other) const;
    bool operator!=(const Method& other) const { return !(*this == other); }
};

struct Type {
    std::string id;                       // stable across rebuilds (C++: the USR)
    std::string name;
    std::string qualifiedName;
    TypeKind kind = TypeKind::Class;
    std::string language;                 // "c++", "bob"
    std::vector<Access> accessLevels;     // the sections a box shows, in order
    std::vector<std::string> templateParams;
    std::vector<std::string> baseIds;     // resolved bases
    std::vector<std::string> baseNames;   // their qualified names, parallel to baseIds
    std::vector<std::string> implementedIds;   // those of baseIds it implements rather than inherits (bob protocols)
    std::vector<std::string> baseSpellings;   // bases that could not be resolved, as written
    // Every class reached through bases outside the project, transitively (Form : newui::View gives newui::View,
    // newui::Component): those can't change while the project is edited, so they're recorded, not looked up.
    std::vector<std::string> outsideBases;
    std::vector<Field> fields;            // in declaration order (= layout order for C++)
    std::vector<Method> methods;
    SourceRange decl;
    std::optional<SourceRange> definition;

    bool operator==(const Type& other) const;
    bool operator!=(const Type& other) const { return !(*this == other); }
};

struct Relation {
    std::string fromId;
    std::string toId;
    RelationKind kind = RelationKind::RefersTo;
    Multiplicity multiplicity = Multiplicity::One;
    Certainty certainty = Certainty::Declared;
    std::string viaMember;                // the field that makes it ("" for inheritance)
    std::string container;                // "std::vector", "std::map" ... ("" when none)
    std::string badge;                    // a rule's note: "owns (raw)?", "ownership unknown"

    bool operator==(const Relation& other) const;
};

// The relations a type's own members make (its bases, then its fields), from the classification stored on each field:
// what Model::relations gives, and what a diagram draws from a published copy of the types.
std::vector<Relation> relationsOf(const Type& type);

class Provider {                          // one per language
public:
    virtual ~Provider() = default;
    virtual std::string language() const = 0;
    // The types the given files contribute to (defined there, or with members defined or used there), rebuilt.
    virtual std::vector<Type> types(const std::vector<std::string>& files) = 0;
    // How the provider compares file names (C++ on Windows: normalized, any case), so the model can tell which of its
    // types came from a changed file.
    virtual std::string fileKey(const std::string& path) const { return path; }

    // The direct bases of a class the model may not hold (declared outside the files it was given): ids and qualified
    // names, parallel. False when the provider doesn't know the class.
    struct Bases {
        std::vector<std::string> ids;
        std::vector<std::string> names;
        std::vector<std::string> outside;   // as Type::outsideBases
    };
    virtual bool basesOf(const std::string& id, Bases& out) { (void)id; (void)out; return false; }
};

// A std-only event: handlers called in the order they were connected.
template <typename... Args>
class Signal {
public:
    using Handler = std::function<void(Args...)>;
    std::size_t connect(Handler handler) {
        handlers_.emplace(++last_, std::move(handler));
        return last_;
    }
    void disconnect(std::size_t token) { handlers_.erase(token); }
    void operator()(Args... args) const {
        for (const auto& entry : handlers_) {
            entry.second(args...);
        }
    }

private:
    std::map<std::size_t, Handler> handlers_;
    std::size_t last_ = 0;
};

class Model {
public:
    Model() = default;
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;

    // One table per language: a type is classified by the table for its `language`.
    void setRules(RuleTables rules);
    void setRules(RuleTable cppRules);   // C++'s only; the others keep theirs
    const RuleTable& rules(const std::string& language = "c++") const { return rules_.forLanguage(language); }

    // Rebuilds what changedFiles contribute to: their types are replaced, a type whose file no longer defines it is
    // removed, and onChanged fires once with the ids that changed (added, removed or different), if any. When a
    // type's bases changed, the types with a field leading to it (or to a class derived from it) are classified
    // again and are among the ids too: the rules read bases (newui::Component) at classify time.
    void update(Provider& provider, const std::vector<std::string>& changedFiles);

    const Type* find(const std::string& id) const;
    std::vector<const Type*> findByName(const std::string& filter) const;   // qualified name contains it, any case
    std::vector<const Type*> derivedFrom(const std::string& id) const;      // direct subclasses
    std::size_t size() const { return types_.size(); }

    // Outgoing relations of one type, from the rule table: its bases, then its fields in order. Events and static
    // fields make none.
    std::vector<Relation> relations(const std::string& id) const;
    // What the language's rule table makes of one field.
    Classification classify(const Field& field, const std::string& language = "c++") const;
    // Every base of a class, transitively, by qualified name: from the model's own types, else from what the provider
    // said at the last update about classes the model doesn't hold.
    std::vector<std::string> allBaseNames(const std::string& id) const;

    Signal<const std::vector<std::string>&> onChanged;   // the ids that changed

private:
    void applyRules(Type& type) const;
    void learnOutside(Provider& provider, const Type& type);
    bool leadsTo(const Type& type, const std::set<std::string>& ids) const;

    std::map<std::string, Type> types_;
    std::map<std::string, Provider::Bases> outside_;   // classes the model doesn't hold: their direct bases
    std::map<std::string, std::string> fileOf_;   // id -> the provider's key of the file that defines it
    RuleTables rules_ = RuleTables::defaults();
};

} // namespace classmodel
