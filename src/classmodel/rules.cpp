#include "classmodel/rules.h"

#include "classmodel/classmodel.h"

#include <lex/json5_parser.h>
#include <lex/utf8.h>

#include <fstream>
#include <sstream>

namespace classmodel {

namespace {

Rule rule(std::string type, std::optional<RelationKind> relation, Multiplicity multiplicity, Certainty certainty,
          std::size_t argument = 0, std::string badge = std::string()) {
    Rule r;
    r.type = std::move(type);
    r.relation = relation;
    r.multiplicity = multiplicity;
    r.certainty = certainty;
    r.argument = argument;
    r.badge = std::move(badge);
    return r;
}

Rule collection(std::string type, Multiplicity multiplicity, std::size_t argument = 0) {
    return rule(std::move(type), std::nullopt, multiplicity, Certainty::Declared, argument);
}

// --- reading `.codetools/classview.json5` ---------------------------------------------------------------------

using lex::json5::ASTNode;
using lex::json5::ASTNodeType;
using lex::json5::PrimitiveKind;

const ASTNode* member(const ASTNode& object, const wchar_t* key) {
    for (const auto& child : object.children()) {
        if (child && child->type == ASTNodeType::Property && child->key == key) {
            return child->valueNode();
        }
    }
    return nullptr;
}

bool stringOf(const ASTNode* node, std::string& out) {
    if (node == nullptr || node->type != ASTNodeType::Primitive || node->primitive != PrimitiveKind::String) {
        return false;
    }
    out = lex::wideToUtf8(lex::json5::decodeString(node->text()));
    return true;
}

template <typename Enum>
bool enumOf(const ASTNode* node, std::initializer_list<std::pair<const char*, Enum>> names, Enum& out, std::string& error,
            const char* what) {
    std::string text;
    if (node == nullptr) {
        return true;
    }
    if (!stringOf(node, text)) {
        error = std::string(what) + " must be a string";
        return false;
    }
    for (const auto& entry : names) {
        if (text == entry.first) {
            out = entry.second;
            return true;
        }
    }
    error = "unknown " + std::string(what) + " \"" + text + "\"";
    return false;
}

bool readRule(const ASTNode& object, Rule& out, std::string& error) {
    if (object.type != ASTNodeType::Object) {
        error = "a rule must be an object";
        return false;
    }
    stringOf(member(object, L"type"), out.type);
    stringOf(member(object, L"badge"), out.badge);
    if (const ASTNode* relation = member(object, L"relation")) {
        RelationKind kind = RelationKind::RefersTo;
        if (!enumOf<RelationKind>(relation, { { "composes", RelationKind::Composes }, { "shares", RelationKind::Shares },
                                              { "refersTo", RelationKind::RefersTo }, { "weak", RelationKind::Weak } },
                                  kind, error, "relation")) {
            return false;
        }
        out.relation = kind;
    }
    if (!enumOf<Multiplicity>(member(object, L"multiplicity"), { { "one", Multiplicity::One }, { "optional", Multiplicity::Optional },
                                                                 { "many", Multiplicity::Many }, { "keyed", Multiplicity::Keyed } },
                              out.multiplicity, error, "multiplicity")) {
        return false;
    }
    if (!enumOf<Certainty>(member(object, L"certainty"), { { "declared", Certainty::Declared }, { "inferred", Certainty::Inferred },
                                                           { "unknown", Certainty::Unknown } },
                           out.certainty, error, "certainty")) {
        return false;
    }
    if (const ASTNode* argument = member(object, L"argument")) {
        if (argument->type != ASTNodeType::Primitive || argument->primitive != PrimitiveKind::Number) {
            error = "argument must be a number";
            return false;
        }
        out.argument = static_cast<std::size_t>(std::stoul(lex::wideToUtf8(argument->text())));
    }
    return true;
}

bool readTable(const ASTNode& cpp, RuleTable& table, std::string& error) {
    if (const ASTNode* rules = member(cpp, L"rules")) {
        if (rules->type != ASTNodeType::Array) {
            error = "rules must be an array";
            return false;
        }
        table.rules.clear();
        for (const auto& child : rules->children()) {
            if (!child || child->isComment()) {
                continue;
            }
            Rule r;
            if (!readRule(*child, r, error)) {
                return false;
            }
            table.rules.push_back(std::move(r));
        }
    }
    if (const ASTNode* value = member(cpp, L"value")) {
        if (!readRule(*value, table.value, error)) {
            return false;
        }
    }
    if (const ASTNode* deleted = member(cpp, L"deletedPointer")) {
        if (!readRule(*deleted, table.deletedPointer, error)) {
            return false;
        }
    }
    if (const ASTNode* events = member(cpp, L"events")) {
        if (events->type != ASTNodeType::Array) {
            error = "events must be an array of type names";
            return false;
        }
        table.events.clear();
        for (const auto& child : events->children()) {
            std::string name;
            if (child && !child->isComment() && stringOf(child.get(), name)) {
                table.events.push_back(name);
            }
        }
    }
    if (const ASTNode* components = member(cpp, L"components")) {
        if (components->type != ASTNodeType::Object) {
            error = "components must be an object";
            return false;
        }
        stringOf(member(*components, L"base"), table.componentBase);
        if (const ASTNode* owned = member(*components, L"owned")) {
            if (!readRule(*owned, table.ownedComponent, error)) {
                return false;
            }
        }
        if (const ASTNode* unknown = member(*components, L"unknown")) {
            if (!readRule(*unknown, table.unknownComponent, error)) {
                return false;
            }
        }
    }
    return true;
}

bool derivesFrom(const TypeRef& type, const std::string& base, const RuleTable::BaseLookup& bases) {
    if (base.empty()) {
        return false;
    }
    if (type.name == base) {
        return true;
    }
    for (const std::string& recorded : type.bases) {   // a class outside the project: its chain as recorded
        if (recorded == base) {
            return true;
        }
    }
    if (!bases || type.id.empty()) {
        return false;
    }
    for (const std::string& b : bases(type.id)) {
        if (b == base) {
            return true;
        }
    }
    return false;
}

} // namespace

RuleTable RuleTable::cppDefaults() {
    RuleTable t;
    t.rules = {
        collection("std::optional", Multiplicity::Optional),
        rule("std::unique_ptr", RelationKind::Composes, Multiplicity::One, Certainty::Declared),
        rule("std::shared_ptr", RelationKind::Shares, Multiplicity::One, Certainty::Declared),
        rule("std::weak_ptr", RelationKind::Weak, Multiplicity::One, Certainty::Declared),
        rule("gsl::owner", RelationKind::Composes, Multiplicity::Optional, Certainty::Declared),
        rule("*", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Inferred),
        rule("&", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred),
        rule("std::span", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred),
        rule("std::reference_wrapper", RelationKind::RefersTo, Multiplicity::One, Certainty::Inferred),
        collection("std::vector", Multiplicity::Many),
        collection("std::list", Multiplicity::Many),
        collection("std::deque", Multiplicity::Many),
        collection("std::array", Multiplicity::Many),
        collection("std::set", Multiplicity::Many),
        collection("std::unordered_set", Multiplicity::Many),
        collection("std::multiset", Multiplicity::Many),
        collection("std::unordered_multiset", Multiplicity::Many),
        collection("std::forward_list", Multiplicity::Many),
        collection("std::flat_set", Multiplicity::Many),
        collection("[]", Multiplicity::Many),
        collection("std::map", Multiplicity::Keyed, 1),
        collection("std::unordered_map", Multiplicity::Keyed, 1),
        collection("std::multimap", Multiplicity::Keyed, 1),
        collection("std::unordered_multimap", Multiplicity::Keyed, 1),
        collection("std::flat_map", Multiplicity::Keyed, 1),
    };
    t.value = rule("", RelationKind::Composes, Multiplicity::One, Certainty::Declared);
    t.deletedPointer = rule("*", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, 0, "owns (raw)?");
    t.events = { "newui::Delegate" };
    t.componentBase = "newui::Component";
    t.ownedComponent = rule("*", RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred);
    t.unknownComponent = rule("*", RelationKind::RefersTo, Multiplicity::Optional, Certainty::Unknown, 0, "ownership unknown");
    return t;
}

RuleTable RuleTable::bobDefaults() {
    RuleTable t;
    t.lookThrough = true;
    t.rules = {
        collection("?", Multiplicity::Optional),
        collection("array", Multiplicity::Many),
        collection("fixedArray", Multiplicity::Many),
        collection("set", Multiplicity::Many),
        collection("dictionary", Multiplicity::Keyed),
        collection("hashtable", Multiplicity::Keyed),
        rule("pointer", RelationKind::RefersTo, Multiplicity::One, Certainty::Declared),
        rule("slice", RelationKind::RefersTo, Multiplicity::One, Certainty::Declared),
        rule("port", RelationKind::RefersTo, Multiplicity::One, Certainty::Declared),
        rule("task", RelationKind::RefersTo, Multiplicity::One, Certainty::Declared),
        rule("weak", RelationKind::Weak, Multiplicity::One, Certainty::Declared),
        rule("unowned", RelationKind::Weak, Multiplicity::One, Certainty::Declared),
        rule("class", RelationKind::Composes, Multiplicity::One, Certainty::Declared),
        rule("protocol", RelationKind::Composes, Multiplicity::One, Certainty::Declared),
        rule("record", RelationKind::Composes, Multiplicity::One, Certainty::Declared),
        rule("enum", RelationKind::Composes, Multiplicity::One, Certainty::Declared),
    };
    return t;
}

RuleTable RuleTable::fromJson5(const std::string& text, std::string* error) {
    return RuleTables::fromJson5(text, error).forLanguage("c++");
}

RuleTable RuleTable::fromFile(const std::string& path, std::string* error) {
    return RuleTables::fromFile(path, error).forLanguage("c++");
}

RuleTables RuleTables::defaults() {
    RuleTables tables;
    tables.set("c++", RuleTable::cppDefaults());
    tables.set("bob", RuleTable::bobDefaults());
    return tables;
}

std::string RuleTables::canonical(const std::string& language) {
    return language == "cpp" ? std::string("c++") : language;
}

const RuleTable& RuleTables::forLanguage(const std::string& language) const {
    static const RuleTable none;
    const auto it = tables_.find(canonical(language));
    return it != tables_.end() ? it->second : none;
}

RuleTables RuleTables::fromJson5(const std::string& text, std::string* error) {
    RuleTables tables = defaults();
    const lex::json5::ParseResult parsed = lex::json5::parse(lex::utf8ToWide(text));
    std::string why;
    if (!parsed.ok() || parsed.root->type != ASTNodeType::Object) {
        why = "not a JSON5 object";
    } else {
        // The older form: rule keys at the top level are C++'s.
        RuleTable cpp = tables.forLanguage("c++");
        if (readTable(*parsed.root, cpp, why)) {
            tables.set("c++", std::move(cpp));
        }
        static const wchar_t* const ruleKeys[] = { L"rules", L"value", L"deletedPointer", L"events", L"components" };
        for (const auto& child : parsed.root->children()) {
            if (!why.empty()) {
                break;
            }
            if (!child || child->type != ASTNodeType::Property) {
                continue;
            }
            bool isRuleKey = false;
            for (const wchar_t* key : ruleKeys) {
                isRuleKey = isRuleKey || child->key == key;
            }
            if (isRuleKey) {
                continue;
            }
            const std::string language = canonical(lex::wideToUtf8(child->key));
            const ASTNode* section = child->valueNode();
            if (section == nullptr || section->type != ASTNodeType::Object) {
                why = language + " must be an object";
                break;
            }
            RuleTable read = tables.forLanguage(language);
            if (readTable(*section, read, why)) {
                tables.set(language, std::move(read));
            }
        }
    }
    if (error != nullptr) {
        *error = why;
    }
    return why.empty() ? tables : defaults();
}

RuleTables RuleTables::fromFile(const std::string& path, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            error->clear();
        }
        return defaults();
    }
    std::ostringstream text;
    text << in.rdbuf();
    return fromJson5(text.str(), error);
}

const Rule* RuleTable::ruleFor(const std::string& type) const {
    for (const Rule& r : rules) {
        if (r.type == type) {
            return &r;
        }
    }
    return nullptr;
}

bool RuleTable::isEvent(const TypeRef& type, const BaseLookup& bases) const {
    if (type.kind != TypeRef::Kind::Named) {
        return false;
    }
    for (const std::string& event : events) {
        if (derivesFrom(type, event, bases)) {
            return true;
        }
    }
    return false;
}

Classification RuleTable::classify(const Field& field, const BaseLookup& bases) const {
    Classification result;
    if (isEvent(field.type, bases)) {
        result.role = Classification::Role::Event;
        return result;
    }
    Multiplicity multiplicity = Multiplicity::One;
    const TypeRef* at = &field.type;
    for (int depth = 0; depth < 16 && at != nullptr; ++depth) {
        // What this level is called in the table.
        std::string key;
        switch (at->kind) {
        case TypeRef::Kind::Named: key = at->name; break;
        case TypeRef::Kind::Pointer: key = "*"; break;
        case TypeRef::Kind::LReference:
        case TypeRef::Kind::RReference: key = "&"; break;
        case TypeRef::Kind::Array: key = "[]"; break;
        default: return result;   // a template parameter, a builtin: no class
        }
        const Rule* r = ruleFor(key);
        if (r == nullptr && at->kind != TypeRef::Kind::Named) {
            return result;
        }
        if (r != nullptr && !r->relation) {
            // A collection: count it and go on into its element.
            if (r->multiplicity == Multiplicity::Many || r->multiplicity == Multiplicity::Keyed) {
                multiplicity = r->multiplicity;
                if (result.container.empty()) {
                    result.container = key;
                }
            } else if (multiplicity == Multiplicity::One) {
                multiplicity = r->multiplicity;
            }
            result.wrappers.push_back(key);
            at = r->argument < at->arguments.size() ? &at->arguments[r->argument] : nullptr;
            continue;
        }

        // The end of the walk: a holder (unique_ptr, a pointer, ...) of `target`, or the class itself by value.
        const Rule* chosen = r;
        const TypeRef* target = at;
        if (r != nullptr) {
            result.wrappers.push_back(key);
            target = r->argument < at->arguments.size() ? &at->arguments[r->argument] : nullptr;
            while (target != nullptr && target->kind == TypeRef::Kind::Pointer && !target->arguments.empty()) {
                target = &target->arguments.front();   // gsl::owner<T*> holds a T
            }
            // On through what the holder holds, counting as the walk above does.
            for (int more = 0; lookThrough && more < 16 && target != nullptr && target->id.empty(); ++more) {
                const Rule* inner = ruleFor(target->name);
                if (inner == nullptr) {
                    break;
                }
                if (inner->multiplicity == Multiplicity::Many || inner->multiplicity == Multiplicity::Keyed) {
                    multiplicity = inner->multiplicity;
                    if (result.container.empty()) {
                        result.container = target->name;
                    }
                } else if (multiplicity == Multiplicity::One) {
                    multiplicity = inner->multiplicity;
                }
                result.wrappers.push_back(target->name);
                target = inner->argument < target->arguments.size() ? &target->arguments[inner->argument] : nullptr;
            }
            if (key == "*" && target != nullptr) {
                if (!componentBase.empty() && derivesFrom(*target, componentBase, bases)) {
                    chosen = field.createdOwnedByClass ? &ownedComponent : &unknownComponent;
                } else if (field.deletedByClass) {
                    chosen = &deletedPointer;
                }
            }
        } else {
            chosen = &value;
        }
        if (target == nullptr || target->kind != TypeRef::Kind::Named || !chosen->relation) {
            return result;
        }
        const bool component = chosen == &ownedComponent || chosen == &unknownComponent;
        const std::string& targetId = !target->id.empty() ? target->id : (component ? target->outsideId : target->id);
        if (targetId.empty()) {
            return result;
        }
        result.role = Classification::Role::Relation;
        result.kind = *chosen->relation;
        result.certainty = chosen->certainty;
        result.badge = chosen->badge;
        result.multiplicity = multiplicity != Multiplicity::One ? multiplicity : chosen->multiplicity;
        result.targetId = targetId;
        return result;
    }
    return result;
}

const char* RuleTable::name(RelationKind kind) {
    switch (kind) {
    case RelationKind::Inherits: return "inherits";
    case RelationKind::Implements: return "implements";
    case RelationKind::Composes: return "composes";
    case RelationKind::Shares: return "shares";
    case RelationKind::RefersTo: return "refersTo";
    case RelationKind::Weak: return "weak";
    }
    return "";
}

const char* RuleTable::name(Multiplicity multiplicity) {
    switch (multiplicity) {
    case Multiplicity::One: return "one";
    case Multiplicity::Optional: return "optional";
    case Multiplicity::Many: return "many";
    case Multiplicity::Keyed: return "keyed";
    }
    return "";
}

const char* RuleTable::name(Certainty certainty) {
    switch (certainty) {
    case Certainty::Declared: return "declared";
    case Certainty::Inferred: return "inferred";
    case Certainty::Unknown: return "unknown";
    }
    return "";
}

} // namespace classmodel
