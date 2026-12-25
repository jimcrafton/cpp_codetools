#pragma once

// The relationship rule table (docs/class-view-plan.md §4): turns a member's type into a relation. One table per
// language and project: built-in defaults, or `.codetools/classview.json5` when the project has one. The table only
// classifies types; nothing in it grants a permission or names a file or a command.

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace classmodel {

struct Field;
struct TypeRef;

enum class RelationKind {
    Inherits, Implements,
    Composes,      // holds it by value, or owns it (unique_ptr, newui owned component)
    Shares,        // shared ownership (shared_ptr)
    RefersTo,      // raw pointer or reference, not owning
    Weak,          // weak_ptr, bob @[weak]/@[unowned]
};
enum class Multiplicity { One, Optional, Many, Keyed /* map */ };
enum class Certainty { Declared, Inferred, Unknown };   // §5.3: how sure the ownership is

// One row. `type` is a wrapper's qualified name ("std::unique_ptr"), or "*" (a pointer), "&" (a reference, either
// kind) or "[]" (a C array). A row with a relation ends the walk at its argument (the class it holds); a row without
// one is a collection: it sets the multiplicity and the walk goes on into its argument.
struct Rule {
    std::string type;
    std::optional<RelationKind> relation;
    Multiplicity multiplicity = Multiplicity::One;
    Certainty certainty = Certainty::Declared;
    std::size_t argument = 0;   // which template argument holds the element (std::map: 1)
    std::string badge;
};

// What one field is.
struct Classification {
    enum class Role { None, Relation, Event };
    Role role = Role::None;
    RelationKind kind = RelationKind::RefersTo;
    Multiplicity multiplicity = Multiplicity::One;
    Certainty certainty = Certainty::Declared;
    std::string targetId;                 // the class it leads to (one of ours)
    std::string container;                // the first collection on the way ("std::vector"), "" when none
    std::string badge;
    std::vector<std::string> wrappers;    // what the walk went through, outermost first

    bool operator==(const Classification& o) const {
        return role == o.role && kind == o.kind && multiplicity == o.multiplicity && certainty == o.certainty &&
               targetId == o.targetId && container == o.container && badge == o.badge && wrappers == o.wrappers;
    }
    bool operator!=(const Classification& o) const { return !(*this == o); }
};

class RuleTable {
public:
    std::vector<Rule> rules;              // first match wins
    Rule value;                           // a class held by value
    Rule deletedPointer;                  // a T* the class deletes
    std::vector<std::string> events;      // these templates are events, not relations ("newui::Delegate")
    // newui's ownership convention (CLAUDE.md "UI classes are views"): a T* to a class derived from `componentBase`
    // that the class creates with itself as owner is ownedComponent; any other such T* is unknownComponent.
    std::string componentBase;
    Rule ownedComponent;
    Rule unknownComponent;
    // A rule with a relation goes on through the collections and holders it holds to the class (bob: `pointer to: (array of:
    // Shape)` uses Shapes); off, the class must be its argument.
    bool lookThrough = false;

    // The built-in C++ table, with this repo's newui rules (harmless elsewhere: nothing derives from newui::Component).
    static RuleTable cppDefaults();
    // bob's, where ownership is declared. A type is spelled for the table as its containers ("array", "hashtable", ...),
    // "?" for an optional, and then what kind of thing the name is: "class", "protocol" (ARC owns it), "record", "enum" (a
    // value), or "weak" / "unowned" when the field says so.
    static RuleTable bobDefaults();
    // A table from `.codetools/classview.json5` text: its `cpp` object's keys replace the defaults' (`rules`, `value`,
    // `deletedPointer`, `events`, `components`), keys it leaves out keep them. On a parse error, the defaults and the
    // reason in `error`.
    static RuleTable fromJson5(const std::string& text, std::string* error = nullptr);
    // The same from a file; the defaults when it doesn't exist (no error then).
    static RuleTable fromFile(const std::string& path, std::string* error = nullptr);

    // A class's bases, transitively, by qualified name, from its own record at the time of asking (Model::allBaseNames).
    using BaseLookup = std::function<std::vector<std::string>(const std::string& id)>;
    Classification classify(const Field& field, const BaseLookup& bases = {}) const;

    static const char* name(RelationKind kind);
    static const char* name(Multiplicity multiplicity);
    static const char* name(Certainty certainty);

private:
    const Rule* ruleFor(const std::string& type) const;
    bool isEvent(const TypeRef& type, const BaseLookup& bases) const;
};

// One RuleTable per language (Type::language: "c++", later "bob"). `.codetools/classview.json5` has a section per
// language, keyed by the language ("c++", or "cpp"); rule keys at the top level are read as "c++" (the older form).
class RuleTables {
public:
    // "c++" -> RuleTable::cppDefaults(), "bob" -> RuleTable::bobDefaults().
    static RuleTables defaults();
    // A section's keys replace that language's defaults' one by one. On a parse error, the defaults and the reason.
    static RuleTables fromJson5(const std::string& text, std::string* error = nullptr);
    static RuleTables fromFile(const std::string& path, std::string* error = nullptr);

    // The language's table; an empty one (no rules: nothing is a relation) for a language with none.
    const RuleTable& forLanguage(const std::string& language) const;
    void set(const std::string& language, RuleTable table) { tables_[canonical(language)] = std::move(table); }
    // "cpp" -> "c++"; others as given.
    static std::string canonical(const std::string& language);

private:
    std::map<std::string, RuleTable> tables_;
};

} // namespace classmodel
