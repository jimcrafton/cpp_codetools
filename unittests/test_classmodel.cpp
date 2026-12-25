// classmodel: the rule table (docs/class-view-plan.md §4) on hand-built types, and Model's incremental update with a
// provider that answers from a map. The C++ provider over real headers is tested in test_classprovider.cpp.

#include <classmodel/classmodel.h>

#include <gtest/gtest.h>

#include <map>

using namespace classmodel;

namespace {

TypeRef named(const std::string& name, std::vector<TypeRef> arguments = {}, const std::string& id = std::string()) {
    TypeRef t;
    t.kind = TypeRef::Kind::Named;
    t.name = name;
    t.id = id;
    t.arguments = std::move(arguments);
    return t;
}

TypeRef shape() { return named("Shape", {}, "c:@S@Shape"); }

TypeRef wrap(TypeRef::Kind kind, TypeRef inner) {
    TypeRef t;
    t.kind = kind;
    t.arguments.push_back(std::move(inner));
    return t;
}

Field fieldOf(TypeRef type) {
    Field f;
    f.name = "f_";
    f.type = std::move(type);
    return f;
}

// What a base lookup answers in these tests: newui's Button chain.
std::vector<std::string> knownBases(const std::string& id) {
    if (id == "c:@N@newui@S@Button") {
        return { "newui::Control", "newui::SubView", "newui::View", "newui::Component" };
    }
    return {};
}

Classification classify(const TypeRef& type, bool deleted = false, bool createdOwned = false) {
    Field f = fieldOf(type);
    f.deletedByClass = deleted;
    f.createdOwnedByClass = createdOwned;
    return RuleTable::cppDefaults().classify(f, knownBases);
}

void expectRelation(const Classification& c, RelationKind kind, Multiplicity multiplicity, Certainty certainty,
                    const char* what) {
    ASSERT_EQ(c.role, Classification::Role::Relation) << what;
    EXPECT_EQ(c.kind, kind) << what;
    EXPECT_EQ(c.multiplicity, multiplicity) << what;
    EXPECT_EQ(c.certainty, certainty) << what;
    EXPECT_EQ(c.targetId, "c:@S@Shape") << what;
}

} // namespace

// §4's table, row by row.
TEST(RuleTable, EveryDefaultRow) {
    expectRelation(classify(shape()), RelationKind::Composes, Multiplicity::One, Certainty::Declared, "T");
    expectRelation(classify(named("std::optional", { shape() })), RelationKind::Composes, Multiplicity::Optional,
                   Certainty::Declared, "optional<T>");
    expectRelation(classify(named("std::unique_ptr", { shape(), named("std::default_delete", { shape() }) })),
                   RelationKind::Composes, Multiplicity::One, Certainty::Declared, "unique_ptr<T>");
    expectRelation(classify(named("std::shared_ptr", { shape() })), RelationKind::Shares, Multiplicity::One,
                   Certainty::Declared, "shared_ptr<T>");
    expectRelation(classify(named("std::weak_ptr", { shape() })), RelationKind::Weak, Multiplicity::One,
                   Certainty::Declared, "weak_ptr<T>");
    expectRelation(classify(named("gsl::owner", { wrap(TypeRef::Kind::Pointer, shape()) })), RelationKind::Composes,
                   Multiplicity::Optional, Certainty::Declared, "gsl::owner<T*>");

    const Classification deleted = classify(wrap(TypeRef::Kind::Pointer, shape()), /*deleted=*/true);
    expectRelation(deleted, RelationKind::Composes, Multiplicity::Optional, Certainty::Inferred, "T* it deletes");
    EXPECT_EQ(deleted.badge, "owns (raw)?");

    expectRelation(classify(wrap(TypeRef::Kind::Pointer, shape())), RelationKind::RefersTo, Multiplicity::Optional,
                   Certainty::Inferred, "T*");
    expectRelation(classify(wrap(TypeRef::Kind::LReference, shape())), RelationKind::RefersTo, Multiplicity::One,
                   Certainty::Inferred, "T&");
    expectRelation(classify(named("std::span", { shape() })), RelationKind::RefersTo, Multiplicity::One,
                   Certainty::Inferred, "span<T>");
    expectRelation(classify(named("std::reference_wrapper", { shape() })), RelationKind::RefersTo, Multiplicity::One,
                   Certainty::Inferred, "reference_wrapper<T>");

    for (const char* many : { "std::vector", "std::list", "std::deque", "std::array", "std::set", "std::unordered_set",
                              "std::multiset", "std::unordered_multiset", "std::forward_list", "std::flat_set" }) {
        expectRelation(classify(named(many, { named("std::unique_ptr", { shape() }) })), RelationKind::Composes,
                       Multiplicity::Many, Certainty::Declared, many);
        EXPECT_EQ(classify(named(many, { shape() })).container, many);
    }
    expectRelation(classify(named("std::vector", { wrap(TypeRef::Kind::Pointer, shape()) })), RelationKind::RefersTo,
                   Multiplicity::Many, Certainty::Inferred, "vector<T*>");
    for (const char* keyed : { "std::map", "std::unordered_map", "std::multimap", "std::unordered_multimap",
                               "std::flat_map" }) {
        const Classification c = classify(named(keyed, { named("std::basic_string"), named("std::shared_ptr", { shape() }) }));
        expectRelation(c, RelationKind::Shares, Multiplicity::Keyed, Certainty::Declared, keyed);
        EXPECT_EQ(c.wrappers, (std::vector<std::string>{ keyed, "std::shared_ptr" }));
    }
}

TEST(RuleTable, NoRelationWithoutOneOfOurClasses) {
    EXPECT_EQ(classify(named("std::basic_string", { named("char") })).role, Classification::Role::None);
    TypeRef param;
    param.kind = TypeRef::Kind::TemplateParameter;
    EXPECT_EQ(classify(named("std::vector", { param })).role, Classification::Role::None);
    TypeRef builtin;
    builtin.kind = TypeRef::Kind::Builtin;
    EXPECT_EQ(classify(wrap(TypeRef::Kind::Pointer, builtin)).role, Classification::Role::None);
}

// newui's rules: a component the class creates with itself as owner is composed; any other is "ownership unknown";
// a Delegate is an event.
TEST(RuleTable, TheProjectsNewuiRules) {
    TypeRef button = named("newui::Button", {}, "c:@N@newui@S@Button");   // its bases come from knownBases()
    Classification owned = classify(wrap(TypeRef::Kind::Pointer, button), false, /*createdOwned=*/true);
    EXPECT_EQ(owned.kind, RelationKind::Composes);
    EXPECT_EQ(owned.certainty, Certainty::Inferred);
    Classification unknown = classify(wrap(TypeRef::Kind::Pointer, button));
    EXPECT_EQ(unknown.kind, RelationKind::RefersTo);
    EXPECT_EQ(unknown.certainty, Certainty::Unknown);
    EXPECT_EQ(unknown.badge, "ownership unknown");
    EXPECT_EQ(classify(named("newui::Delegate", { button })).role, Classification::Role::Event);
}

TEST(RuleTable, AProjectFileReplacesWhatItNames) {
    std::string error;
    const RuleTable table = RuleTable::fromJson5(R"({
        // QList holds many, and this project's pointers are owned by default
        cpp: {
            rules: [
                { type: "QList", multiplicity: "many" },
                { type: "*", relation: "composes", multiplicity: "optional", certainty: "inferred" },
            ],
            events: ["Signal"],
        },
    })", &error);
    EXPECT_EQ(error, "");
    Field list = fieldOf(named("QList", { wrap(TypeRef::Kind::Pointer, shape()) }));
    const Classification c = table.classify(list);
    EXPECT_EQ(c.kind, RelationKind::Composes);
    EXPECT_EQ(c.multiplicity, Multiplicity::Many);
    EXPECT_EQ(table.classify(fieldOf(named("Signal"))).role, Classification::Role::Event);
    EXPECT_EQ(table.componentBase, "newui::Component") << "what the file leaves out keeps the default";

    const RuleTable bad = RuleTable::fromJson5("{ cpp: { rules: [ { type: \"x\", relation: \"owns\" } ] } }", &error);
    EXPECT_NE(error.find("unknown relation"), std::string::npos) << error;
    EXPECT_EQ(bad.rules.size(), RuleTable::cppDefaults().rules.size()) << "a bad file: the defaults";
    RuleTable::fromFile("Z:/no/such/classview.json5", &error);
    EXPECT_EQ(error, "") << "no file: the defaults, quietly";
}

TEST(RuleTables, OneTablePerLanguage) {
    std::string error;
    // Rule keys at the top level are C++'s (the old format); any other key is a language's section.
    const RuleTables tables = RuleTables::fromJson5(R"({
        events: ["Signal"],
        bob: { events: ["Event"] },
    })", &error);
    EXPECT_EQ(error, "");
    EXPECT_EQ(tables.forLanguage("c++").classify(fieldOf(named("Signal"))).role, Classification::Role::Event);
    EXPECT_EQ(tables.forLanguage("cpp").classify(fieldOf(named("Signal"))).role, Classification::Role::Event) << "cpp is c++";
    EXPECT_NE(tables.forLanguage("c++").classify(fieldOf(named("Event"))).role, Classification::Role::Event);
    EXPECT_EQ(tables.forLanguage("bob").classify(fieldOf(named("Event"))).role, Classification::Role::Event);
    EXPECT_NE(tables.forLanguage("bob").classify(fieldOf(named("Signal"))).role, Classification::Role::Event);
    EXPECT_TRUE(tables.forLanguage("other").rules.empty()) << "a language with no table: nothing is a relation";
    EXPECT_EQ(RuleTables::defaults().forLanguage("c++").rules.size(), RuleTable::cppDefaults().rules.size());
}

TEST(RuleTables, TheModelClassifiesByTheTypesLanguage) {
    RuleTables tables = RuleTables::defaults();
    RuleTable bob;
    bob.events = { "Event" };
    tables.set("bob", bob);
    Model model;
    model.setRules(tables);
    EXPECT_EQ(model.classify(fieldOf(named("Event")), "bob").role, Classification::Role::Event);
    EXPECT_NE(model.classify(fieldOf(named("Event")), "c++").role, Classification::Role::Event);
}

namespace {

// Types per file, as a provider would build them.
class MapProvider : public Provider {
public:
    std::map<std::string, std::vector<Type>> byFile;
    std::vector<std::string> asked;
    std::string language() const override { return "test"; }
    std::vector<Type> types(const std::vector<std::string>& files) override {
        std::vector<Type> out;
        for (const std::string& f : files) {
            asked.push_back(f);
            for (const Type& t : byFile[f]) {
                out.push_back(t);
            }
        }
        return out;
    }
};

Type typeIn(const std::string& file, const std::string& id, std::vector<Field> fields = {}) {
    Type t;
    t.id = id;
    t.name = id;
    t.qualifiedName = id;
    t.decl.file = file;
    t.definition = t.decl;
    t.fields = std::move(fields);
    return t;
}

} // namespace

TEST(Model, UpdatesOnlyWhatChangedAndSaysWhich) {
    MapProvider provider;
    Field shapes = fieldOf(named("std::vector", { named("std::unique_ptr", { shape() }) }));
    shapes.name = "shapes_";
    provider.byFile["canvas.h"] = { typeIn("canvas.h", "c:@S@Canvas", { shapes }) };
    provider.byFile["shape.h"] = { typeIn("shape.h", "c:@S@Shape") };

    Model model;
    std::vector<std::vector<std::string>> fired;
    model.onChanged.connect([&fired](const std::vector<std::string>& ids) { fired.push_back(ids); });
    model.update(provider, { "canvas.h", "shape.h" });
    ASSERT_EQ(fired.size(), 1u);
    EXPECT_EQ(fired[0], (std::vector<std::string>{ "c:@S@Canvas", "c:@S@Shape" }));
    ASSERT_NE(model.find("c:@S@Canvas"), nullptr);
    EXPECT_EQ(model.find("c:@S@Canvas")->fields[0].type.targetId, "c:@S@Shape") << "the rules fill it";

    const std::vector<Relation> relations = model.relations("c:@S@Canvas");
    ASSERT_EQ(relations.size(), 1u);
    EXPECT_EQ(relations[0].toId, "c:@S@Shape");
    EXPECT_EQ(relations[0].kind, RelationKind::Composes);
    EXPECT_EQ(relations[0].multiplicity, Multiplicity::Many);
    EXPECT_EQ(relations[0].viaMember, "shapes_");
    EXPECT_EQ(relations[0].container, "std::vector");

    model.update(provider, { "shape.h" });
    EXPECT_EQ(fired.size(), 1u) << "nothing different: no event";

    provider.byFile["shape.h"] = { typeIn("shape.h", "c:@S@Shape", { fieldOf(named("Color")) }) };
    model.update(provider, { "shape.h" });
    ASSERT_EQ(fired.size(), 2u);
    EXPECT_EQ(fired[1], (std::vector<std::string>{ "c:@S@Shape" }));

    provider.byFile["shape.h"].clear();
    model.update(provider, { "shape.h" });
    ASSERT_EQ(fired.size(), 3u);
    EXPECT_EQ(fired[2], (std::vector<std::string>{ "c:@S@Shape" })) << "removed";
    EXPECT_EQ(model.find("c:@S@Shape"), nullptr);
    EXPECT_NE(model.find("c:@S@Canvas"), nullptr) << "another file's type stays";
}

TEST(Model, FindsByNameAndDerivedClasses) {
    MapProvider provider;
    Type circle = typeIn("shapes.h", "c:@S@Circle");
    circle.qualifiedName = "geo::Circle";
    circle.baseIds = { "c:@S@Shape" };
    Type square = typeIn("shapes.h", "c:@S@Square");
    square.qualifiedName = "geo::Square";
    square.baseIds = { "c:@S@Shape" };
    provider.byFile["shapes.h"] = { typeIn("shapes.h", "c:@S@Shape"), circle, square };
    Model model;
    model.update(provider, { "shapes.h" });
    EXPECT_EQ(model.findByName("GEO::").size(), 2u);
    const std::vector<const Type*> derived = model.derivedFrom("c:@S@Shape");
    ASSERT_EQ(derived.size(), 2u);
    EXPECT_EQ(derived[0]->qualifiedName, "geo::Circle");
    const std::vector<Relation> relations = model.relations("c:@S@Circle");
    ASSERT_EQ(relations.size(), 1u);
    EXPECT_EQ(relations[0].kind, RelationKind::Inherits);
}

// bob's table on types as ide/BobClasses spells them (CL-6).
TEST(RuleTables, BobsContainersAndReferences) {
    const RuleTable bob = RuleTables::defaults().forLanguage("bob");
    const auto of = [&bob](const TypeRef& type) { return bob.classify(fieldOf(type)); };
    const TypeRef held = named("class", { shape() });
    const auto expect = [&](const TypeRef& type, RelationKind kind, Multiplicity multiplicity, const char* what) {
        expectRelation(of(type), kind, multiplicity, Certainty::Declared, what);
    };
    expect(held, RelationKind::Composes, Multiplicity::One, "a class: ARC owns it");
    expect(named("protocol", { shape() }), RelationKind::Composes, Multiplicity::One, "a protocol");
    expect(named("record", { shape() }), RelationKind::Composes, Multiplicity::One, "a record: a value");
    expect(named("enum", { shape() }), RelationKind::Composes, Multiplicity::One, "an enum: a value");
    expect(named("?", { held }), RelationKind::Composes, Multiplicity::Optional, "T?");
    expect(named("?", { named("weak", { shape() }) }), RelationKind::Weak, Multiplicity::Optional, "@[weak] T?");
    expect(named("unowned", { shape() }), RelationKind::Weak, Multiplicity::One, "@[unowned] T");
    expect(named("array", { held }), RelationKind::Composes, Multiplicity::Many, "array of:");
    expect(named("fixedArray", { held }), RelationKind::Composes, Multiplicity::Many, "a fixed array");
    expect(named("set", { held }), RelationKind::Composes, Multiplicity::Many, "a set");
    expect(named("dictionary", { held }), RelationKind::Composes, Multiplicity::Keyed, "a dictionary");
    expect(named("hashtable", { held, named("string") }), RelationKind::Composes, Multiplicity::Keyed, "a hashtable's values");
    expect(named("hashtable", { named("array", { named("?", { held }) }) }), RelationKind::Composes, Multiplicity::Many, "arrays in a hashtable");
    for (const char* holder : { "pointer", "slice", "port", "task" }) {
        expect(named(holder, { held }), RelationKind::RefersTo, Multiplicity::One, holder);
        expect(named(holder, { named("array", { held }) }), RelationKind::RefersTo, Multiplicity::Many, holder);
    }
    EXPECT_NE(of(named("class", { named("Outside") })).role, Classification::Role::Relation) << "not a class of the project";
    TypeRef other;
    other.kind = TypeRef::Kind::Other;
    EXPECT_NE(of(named("array", { other })).role, Classification::Role::Relation) << "unresolved: no edge";

    std::string error;
    const RuleTables changed = RuleTables::fromJson5(R"({ bob: { rules: [ { type: "class", relation: "shares" } ] } })", &error);
    EXPECT_EQ(error, "");
    EXPECT_EQ(changed.forLanguage("bob").classify(fieldOf(held)).kind, RelationKind::Shares) << "classview.json5 overrides it";
}

TEST(RuleTables, AnImplementedBaseIsImplements) {
    Type type;
    type.id = "a";
    type.baseIds = { "b", "p" };
    type.baseNames = { "B", "P" };
    type.implementedIds = { "p" };
    const std::vector<Relation> relations = relationsOf(type);
    ASSERT_EQ(relations.size(), 2u);
    EXPECT_EQ(relations[0].kind, RelationKind::Inherits);
    EXPECT_EQ(relations[1].kind, RelationKind::Implements);
}
