#pragma once

// The class model behind the class view, class diagrams and the Claude class tools (docs/class-view-plan.md §2):
// language-neutral types rebuilt from the code by one Provider per language, and the relations between them derived
// from member types by a rule table (rules.h). Standard library only.

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "classmodel/rules.h"

namespace classmodel {

enum class TypeKind { Class, Struct, Union, Enum, Interface /* bob protocol */, Record /* bob */, Alias };
enum class Access { Public, Protected, Private, None };

struct SourceRange {
    std::string file;
    std::size_t line = 0;      // 1-based; 0: unknown
    std::size_t column = 0;
    std::size_t endLine = 0;   // 0: only the start is known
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
    std::vector<std::string> bases;       // Named, ours: every base class, transitively, qualified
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
    std::string language;                 // "c++", later "bob"
    std::vector<Access> accessLevels;     // the sections a box shows, in order
    std::vector<std::string> templateParams;
    std::vector<std::string> baseIds;     // resolved bases
    std::vector<std::string> baseSpellings;   // bases that could not be resolved, as written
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

class Provider {                          // one per language
public:
    virtual ~Provider() = default;
    virtual std::string language() const = 0;
    // The types the given files contribute to (defined there, or with members defined or used there), rebuilt.
    virtual std::vector<Type> types(const std::vector<std::string>& files) = 0;
    // How the provider compares file names (C++ on Windows: normalized, any case), so the model can tell which of its
    // types came from a changed file.
    virtual std::string fileKey(const std::string& path) const { return path; }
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

    void setRules(RuleTable rules);
    const RuleTable& rules() const { return rules_; }

    // Rebuilds what changedFiles contribute to: their types are replaced, a type whose file no longer defines it is
    // removed, and onChanged fires once with the ids that changed (added, removed or different), if any.
    void update(Provider& provider, const std::vector<std::string>& changedFiles);

    const Type* find(const std::string& id) const;
    std::vector<const Type*> findByName(const std::string& filter) const;   // qualified name contains it, any case
    std::vector<const Type*> derivedFrom(const std::string& id) const;      // direct subclasses
    std::size_t size() const { return types_.size(); }

    // Outgoing relations of one type, from the rule table: its bases, then its fields in order. Events and static
    // fields make none.
    std::vector<Relation> relations(const std::string& id) const;
    // What the rule table makes of one field.
    Classification classify(const Field& field) const { return rules_.classify(field); }

    Signal<const std::vector<std::string>&> onChanged;   // the ids that changed

private:
    void applyRules(Type& type) const;

    std::map<std::string, Type> types_;
    std::map<std::string, std::string> fileOf_;   // id -> the provider's key of the file that defines it
    RuleTable rules_ = RuleTable::cppDefaults();
};

} // namespace classmodel
